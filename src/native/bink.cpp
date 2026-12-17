// binkw32.dll replacement: Bink videos (.bik) decoded with FFmpeg (libavformat's bink demuxer, libavcodec's binkvideo).
// The game uses the "frame buffers" flavour of the Bink API: BinkGetFrameBuffersInfo tells it how large the Y / cR / cB
// planes are, it allocates them (D3D textures it locks) and hands them back with BinkRegisterFrameBuffers; BinkDoFrame
// then decodes the current frame into the registered planes, BinkNextFrame advances, BinkWait paces by the frame rate.
// Audio: not played yet (the audio tracks are skipped); the video clock is the wall clock.
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cctype>
#include <condition_variable>
#include <cstring>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "win.h"

#ifdef OUTLASTRE_FFMPEG
extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/imgutils.h>
}
#endif

namespace native {

void MovieAudioPush(int track, const float* stereo, int frames, int rate);  // movie_audio.cpp
void MovieAudioClear();

// Open full-screen movies (not the menu backgrounds), for the touch controls (nativeGameState).
std::atomic<int> g_movies_open{0};
std::atomic<int> g_menu_videos_open{0};  // the menu backgrounds: the main menu is up (autoplay wait_menu)
extern std::atomic<uint64_t> g_frames;  // d3d9.cpp
std::atomic<uint64_t> g_bink_frame{0};  // the last presented frame a movie decoded on: "a movie plays now"

namespace {

// BINK record fields the game reads (bink.h): Width, Height, Frames, FrameNum, LastFrameNum, FrameRate, FrameRateDiv,
// ReadError, OpenFlags, ... The record is 0x200 bytes; our own state pointer lives in the last dword.
constexpr uint32_t kBinkSize = 0x200;
constexpr uint32_t kOffHost = 0x1fc;

struct Bink {
#ifdef OUTLASTRE_FFMPEG
    AVFormatContext* fmt = nullptr;
    AVCodecContext* vdec = nullptr;
    AVFrame* frame = nullptr;       // the frame the game reads (BinkDoFrame)
    AVFrame* back = nullptr;        // the worker decodes the next one here; swapped with frame under wm
    // One worker per movie decodes a frame ahead (libavcodec stays off the game's render thread).
    std::thread worker;
    std::mutex wm;
    std::condition_variable wcv;
    bool want = false, ready = false, done = false, stop = false;
    AVPacket* pkt = nullptr;
    int vstream = -1;
    // sound: up to 4 audio streams (the tracks the game asked for), each decoded into the movie audio queue
    AVCodecContext* adec[4] = {};
    int astream[4] = {-1, -1, -1, -1};
    AVFrame* aframe = nullptr;
    AVIOContext* avio = nullptr;  // a movie the game already read into memory (UE3: BinkOpen on the file's bytes)
    uint32_t mem = 0, mem_size = 0, mem_pos = 0;
#endif
    uint32_t guest = 0, width = 0, height = 0, frames = 0;
    uint32_t fb_guest = 0;          // BINKFRAMEBUFFERS registered by the game
    int decoded = 0;                // frames decoded so far
    int next_set = 0;
    bool paused = false, eof = false;
    bool movie = false;  // counted in g_movies_open
    std::chrono::steady_clock::time_point start;
    bool started = false;
    uint32_t rate = 30000, rate_div = 1000;
};

std::mutex g_mutex;
std::map<uint32_t, Bink*> g_binks;
std::vector<uint32_t> g_tracks;  // BinkSetSoundTrack: the track IDs the next BinkOpen with BINKSNDTRACK plays

Bink* Find(uint32_t guest) {
    std::lock_guard<std::mutex> lock(g_mutex);
    auto it = g_binks.find(guest);
    return it == g_binks.end() ? nullptr : it->second;
}

uint32_t Align16(uint32_t v) { return (v + 15) & ~15u; }

#ifdef OUTLASTRE_FFMPEG
// The audio packet in b->pkt, if it belongs to a played track: decoded and queued (mono goes to both sides).
void DecodeAudio(Bink* b) {
    for (int t = 0; t < 4; ++t) {
        if (b->astream[t] != b->pkt->stream_index || !b->adec[t] || avcodec_send_packet(b->adec[t], b->pkt) < 0) continue;
        std::vector<float> st;
        while (avcodec_receive_frame(b->adec[t], b->aframe) == 0) {
            const AVFrame* f = b->aframe;
            const int n = f->nb_samples, nc = f->ch_layout.nb_channels;
            const bool planar = av_sample_fmt_is_planar(AVSampleFormat(f->format));
            const bool flt = f->format == AV_SAMPLE_FMT_FLT || f->format == AV_SAMPLE_FMT_FLTP;
            if (nc < 1 || (!flt && f->format != AV_SAMPLE_FMT_S16 && f->format != AV_SAMPLE_FMT_S16P)) continue;
            st.resize(size_t(2 * n));
            for (int i = 0; i < n; ++i)
                for (int ch = 0; ch < 2; ++ch) {
                    const int c = ch < nc ? ch : 0;
                    const size_t sz = flt ? 4 : 2;
                    const uint8_t* q = planar ? f->extended_data[c] + size_t(i) * sz : f->data[0] + size_t(i * nc + c) * sz;
                    st[size_t(2 * i + ch)] = flt ? *reinterpret_cast<const float*>(q) : *reinterpret_cast<const int16_t*>(q) / 32768.0f;
                }
            MovieAudioPush(t, st.data(), n, f->sample_rate);
        }
        return;
    }
}

// Next video frame into out (decoded in decode order); false at the end of the file.
bool DecodeNext(Bink* b, AVFrame* out) {
    while (true) {
        int r = avcodec_receive_frame(b->vdec, out);
        if (r == 0) return true;
        if (r != AVERROR(EAGAIN)) return false;
        r = av_read_frame(b->fmt, b->pkt);
        if (r < 0) {
            avcodec_send_packet(b->vdec, nullptr);  // flush
            r = avcodec_receive_frame(b->vdec, out);
            return r == 0;
        }
        if (b->pkt->stream_index == b->vstream) avcodec_send_packet(b->vdec, b->pkt);
        else DecodeAudio(b);
        av_packet_unref(b->pkt);
    }
}

// Worker: decodes one frame whenever the game has taken the previous one (`want`), then waits.
void Worker(Bink* b) {
    std::unique_lock<std::mutex> lock(b->wm);
    while (true) {
        b->wcv.wait(lock, [b] { return b->want || b->stop; });
        if (b->stop) return;
        b->want = false;
        lock.unlock();
        const bool ok = DecodeNext(b, b->back);
        lock.lock();
        (ok ? b->ready : b->done) = true;
        b->wcv.notify_all();
    }
}

// The decoded frame is in b->frame; false at the end of the file. Waits for the worker if it is not ready yet.
bool TakeFrame(Bink* b) {
    std::unique_lock<std::mutex> lock(b->wm);
    b->wcv.wait(lock, [b] { return b->ready || b->done; });
    if (!b->ready) return false;
    std::swap(b->frame, b->back);
    b->ready = false;
    b->want = true;
    b->wcv.notify_all();
    return true;
}

// Stops and joins the worker (BinkClose, and before any seek).
void StopWorker(Bink* b) {
    if (!b->worker.joinable()) return;
    {
        std::lock_guard<std::mutex> lock(b->wm);
        b->stop = true;
    }
    b->wcv.notify_all();
    b->worker.join();
}
#endif

// ---- the API (stdcall) ----

#ifdef OUTLASTRE_FFMPEG
int MemRead(void* opaque, uint8_t* buf, int n) {
    auto* b = static_cast<Bink*>(opaque);
    n = int(std::min<uint32_t>(uint32_t(n), b->mem_size - b->mem_pos));
    if (n <= 0) return AVERROR_EOF;
    memcpy(buf, Ptr<uint8_t>(b->mem + b->mem_pos), size_t(n));
    b->mem_pos += uint32_t(n);
    return n;
}
int64_t MemSeek(void* opaque, int64_t off, int whence) {
    auto* b = static_cast<Bink*>(opaque);
    if (whence == AVSEEK_SIZE) return b->mem_size;
    int64_t p = (whence & ~AVSEEK_FORCE) == SEEK_CUR ? b->mem_pos + off : (whence & ~AVSEEK_FORCE) == SEEK_END ? b->mem_size + off : off;
    if (p < 0 || p > b->mem_size) return -1;
    b->mem_pos = uint32_t(p);
    return p;
}
#endif

void k_BinkOpen(Ctx* c) {  // HBINK BinkOpen(const char* name, u32 flags)
    // UE3 passes the movie's bytes (BINKFROMMEMORY): they start with the Bink signature, the size is at +4
    const uint32_t name = Arg(c, 0);
    const bool in_memory = R8(name) == 'B' && R8(name + 1) == 'I' && R8(name + 2) == 'K';
    std::string path = in_memory ? "<memory>" : HostPath(Str(name));
    uint32_t flags = Arg(c, 1);
#ifdef OUTLASTRE_FFMPEG
    if (getenv("OUTLASTRE_NO_VIDEO")) {  // test what a build without FFmpeg does
        Return(c, 0, 2);
        return;
    }
    auto* b = new Bink();
    if (in_memory) {
        b->mem = name;
        b->mem_size = R32(name + 4) + 8;
        b->avio = avio_alloc_context(static_cast<unsigned char*>(av_malloc(1 << 16)), 1 << 16, 0, b, MemRead, nullptr, MemSeek);
        b->fmt = avformat_alloc_context();
        b->fmt->pb = b->avio;
    }
    if (avformat_open_input(&b->fmt, in_memory ? nullptr : path.c_str(), nullptr, nullptr) < 0 ||
        avformat_find_stream_info(b->fmt, nullptr) < 0) {
        Log("BinkOpen(%s): cannot open", path.c_str());
        if (b->fmt) avformat_close_input(&b->fmt);
        delete b;
        Return(c, 0, 2);
        return;
    }
    for (unsigned i = 0; i < b->fmt->nb_streams; ++i) {
        if (b->fmt->streams[i]->codecpar->codec_type == AVMEDIA_TYPE_VIDEO) {
            b->vstream = int(i);
            break;
        }
    }
    if (b->vstream < 0) {
        avformat_close_input(&b->fmt);
        delete b;
        Return(c, 0, 2);
        return;
    }
    AVStream* vs = b->fmt->streams[b->vstream];
    const AVCodec* codec = avcodec_find_decoder(vs->codecpar->codec_id);
    b->vdec = avcodec_alloc_context3(codec);
    avcodec_parameters_to_context(b->vdec, vs->codecpar);
    if (!codec || avcodec_open2(b->vdec, codec, nullptr) < 0) {
        Log("BinkOpen(%s): no decoder", path.c_str());
        avcodec_free_context(&b->vdec);
        avformat_close_input(&b->fmt);
        delete b;
        Return(c, 0, 2);
        return;
    }
    b->frame = av_frame_alloc();
    b->back = av_frame_alloc();
    b->pkt = av_packet_alloc();
    // Sound, as binkw32 does it: with BINKSNDTRACK the tracks named by BinkSetSoundTrack, else the first track. Audio streams follow the video one; their id is the Bink track ID.
    std::string tracks;
    for (unsigned i = 0, t = 0, first = 1; i < b->fmt->nb_streams && t < 4; ++i) {
        AVStream* as = b->fmt->streams[i];
        if (as->codecpar->codec_type != AVMEDIA_TYPE_AUDIO) continue;
        bool want = (flags & 0x4000) ? std::find(g_tracks.begin(), g_tracks.end(), uint32_t(as->id)) != g_tracks.end() : first;
        first = 0;
        tracks += " " + std::to_string(as->id) + (want ? "*" : "");
        const AVCodec* ac = want ? avcodec_find_decoder(as->codecpar->codec_id) : nullptr;
        if (!ac) continue;
        AVCodecContext* ad = avcodec_alloc_context3(ac);
        if (ad && avcodec_parameters_to_context(ad, as->codecpar) >= 0 && avcodec_open2(ad, ac, nullptr) >= 0) {
            b->adec[t] = ad;
            b->astream[t++] = int(i);
        } else {
            avcodec_free_context(&ad);
        }
    }
    if (b->adec[0]) b->aframe = av_frame_alloc();
    if (!tracks.empty()) Log("BinkOpen(%s): audio tracks%s (* played)", path.c_str(), tracks.c_str());
    b->width = uint32_t(vs->codecpar->width);
    b->height = uint32_t(vs->codecpar->height);
    int64_t n = vs->nb_frames;
    if (n <= 0 && vs->duration > 0) n = vs->duration;  // the bink demuxer counts the duration in frames
    if (n <= 0) n = 1000000;
    b->frames = uint32_t(n);
    AVRational fr = vs->avg_frame_rate.num ? vs->avg_frame_rate : vs->r_frame_rate;
    if (fr.num > 0 && fr.den > 0) {
        b->rate = uint32_t(fr.num);
        b->rate_div = uint32_t(fr.den);
    }
    b->guest = HeapAlloc(kBinkSize);
    memset(Ptr<void>(b->guest), 0, kBinkSize);
    W32(b->guest + 0, b->width);
    W32(b->guest + 4, b->height);
    W32(b->guest + 8, b->frames);
    W32(b->guest + 12, 1);  // FrameNum (1-based)
    W32(b->guest + 16, 0);  // LastFrameNum
    W32(b->guest + 20, b->rate);
    W32(b->guest + 24, b->rate_div);
    W32(b->guest + 32, flags);  // OpenFlags
    W32(b->guest + kOffHost, 0);
    b->want = true;  // prefetch the first frame
    b->worker = std::thread(Worker, b);
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        g_binks[b->guest] = b;
    }
    std::string lower = path;
    for (char& ch : lower) ch = char(tolower((unsigned char)ch));
    // a full-screen movie, not a menu background and not one UE3 plays on a surface in the world (opened with
    // 0x00100000: the 720x480 monitor videos; the full-screen logos come without it)
    b->movie = lower.find("menu") == std::string::npos && !(flags & 0x00100000u);
    if (b->movie) ++g_movies_open;
    else ++g_menu_videos_open;
    Log("BinkOpen(%s, flags %x) -> %08x: %ux%u, %u frames, %u/%u fps", path.c_str(), flags, b->guest, b->width, b->height,
        b->frames, b->rate, b->rate_div);
    Return(c, b->guest, 2);
#else
    (void)path;
    (void)flags;
    Return(c, 0, 2);  // no FFmpeg in this build: movies fail to open
#endif
}

void k_BinkClose(Ctx* c) {
    uint32_t g = Arg(c, 0);
    Bink* b = nullptr;
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        auto it = g_binks.find(g);
        if (it != g_binks.end()) {
            b = it->second;
            g_binks.erase(it);
        }
    }
    if (b) {
        if (b->movie) --g_movies_open;
        else --g_menu_videos_open;
#ifdef OUTLASTRE_FFMPEG
        StopWorker(b);
        av_frame_free(&b->frame);
        av_frame_free(&b->back);
        av_packet_free(&b->pkt);
        avcodec_free_context(&b->vdec);
        for (auto*& ad : b->adec) avcodec_free_context(&ad);
        av_frame_free(&b->aframe);
        MovieAudioClear();
        avformat_close_input(&b->fmt);
        if (b->avio) av_freep(&b->avio->buffer), avio_context_free(&b->avio);
#endif
        HeapFree(g);
        delete b;
    }
    Return(c, 0, 1);
}

// BINKFRAMEBUFFERS: TotalFrames, YABufferWidth/Height, cRcBBufferWidth/Height, FrameNum (+0x14: the set the last BinkDoFrame
// decoded into; the game reads it to pick the planes it uploads), then two plane sets (at +0x18)
// (48 bytes each) of four planes {u32 Allocate; void* Buffer; u32 BufferPitch;} (Y, cR, cB, A). Bink sets Allocate for the
// planes the application has to provide; the application allocates them and fills Buffer and BufferPitch.
void k_BinkGetFrameBuffersInfo(Ctx* c) {
    Bink* b = Find(Arg(c, 0));
    uint32_t fb = Arg(c, 1);
    if (!b || !fb) { Return(c, 0, 2); return; }
    for (uint32_t i = 0; i < 0x18 + 96; i += 4) W32(fb + i, 0);
    W32(fb + 0, 2);                        // TotalFrames: two buffer sets
    W32(fb + 4, Align16(b->width));        // YABufferWidth
    W32(fb + 8, Align16(b->height));       // YABufferHeight
    W32(fb + 12, Align16(b->width) / 2);   // cRcBBufferWidth
    W32(fb + 16, Align16(b->height) / 2);  // cRcBBufferHeight
    for (uint32_t set = 0; set < 2; ++set)
        for (uint32_t plane = 0; plane < 3; ++plane) W32(fb + 0x18 + 48 * set + 12 * plane, 1);  // Allocate (no alpha plane)
    Return(c, 1, 2);
}

void k_BinkRegisterFrameBuffers(Ctx* c) {
    if (Bink* b = Find(Arg(c, 0))) b->fb_guest = Arg(c, 1);
    Return(c, 0, 2);
}

void k_BinkDoFrame(Ctx* c) {
    Bink* b = Find(Arg(c, 0));
    if (b && !b->started) {
        b->started = true;
        b->start = std::chrono::steady_clock::now();
    }
#ifdef OUTLASTRE_FFMPEG
    if (b && b->decoded == 0 && !b->eof) {
        const uint32_t p = b->fb_guest ? b->fb_guest + 0x18 : 0;
        Log("BinkDoFrame(%08x): frame buffers %08x, Y plane %08x pitch %u", Arg(c, 0), b->fb_guest, p ? R32(p + 4) : 0,
            p ? R32(p + 8) : 0);
    }
    if (b && b->fb_guest && !b->eof) {
        if (!TakeFrame(b)) {
            Log("BinkDoFrame(%08x): no more frames after %u", Arg(c, 0), b->decoded);
            b->eof = true;
        } else {
            uint32_t set = uint32_t(b->next_set);
            b->next_set ^= 1;
            uint32_t planes = b->fb_guest + 0x18 + 48 * set;  // Y, cR, cB, A: {Allocate, Buffer, BufferPitch}
            // AVFrame: data[0] = Y, data[1] = Cb, data[2] = Cr. Bink's "cR"/"cB" planes: V then U.
            struct Src { const uint8_t* p; int stride; uint32_t w, h; } src[3] = {
                {b->frame->data[0], b->frame->linesize[0], b->width, b->height},
                {b->frame->data[2], b->frame->linesize[2], b->width / 2, b->height / 2},  // cR = V
                {b->frame->data[1], b->frame->linesize[1], b->width / 2, b->height / 2},  // cB = U
            };
            for (int p = 0; p < 3; ++p) {
                uint32_t dst = R32(planes + 12 * uint32_t(p) + 4), pitch = R32(planes + 12 * uint32_t(p) + 8);
                if (!dst) continue;
                for (uint32_t y = 0; y < src[p].h; ++y) memcpy(Ptr<uint8_t>(dst + y * pitch), src[p].p + size_t(y) * size_t(src[p].stride), src[p].w);
            }
            if (uint32_t a = R32(planes + 36 + 4); a) {  // alpha plane provided: opaque
                uint32_t pitch = R32(planes + 36 + 8);
                for (uint32_t y = 0; y < b->height; ++y) memset(Ptr<uint8_t>(a + y * pitch), 255, b->width);
            }
            W32(b->fb_guest + 0x14, set);  // FrameNum: the set just decoded
            ++b->decoded;
            if (b->movie) g_bink_frame.store(g_frames.load(std::memory_order_relaxed), std::memory_order_relaxed);
        }
    }
#endif
    Return(c, 0, 1);
}

// BinkGoto(bink, frame, flags): frames are 1-based. The worker is joined and restarted, the demuxer rewound to the start
// (Bink keyframes only guarantee a clean restart at 0) and frame-1 frames decoded and dropped, so the next BinkDoFrame delivers `frame`.
void k_BinkGoto(Ctx* c) {
    Bink* b = Find(Arg(c, 0));
#ifdef OUTLASTRE_FFMPEG
    if (b && b->fb_guest) {
        static std::atomic<int> logged{0};
        const uint32_t frame = std::max<uint32_t>(1, std::min<uint32_t>(Arg(c, 1), b->frames));
        if (logged.fetch_add(1) < 12) Log("BinkGoto(%08x, %u)", Arg(c, 0), Arg(c, 1));
        StopWorker(b);
        if (av_seek_frame(b->fmt, b->vstream, 0, AVSEEK_FLAG_BACKWARD) < 0) Log("BinkGoto(%08x): seek failed", Arg(c, 0));
        avcodec_flush_buffers(b->vdec);
        for (auto* ad : b->adec)
            if (ad) avcodec_flush_buffers(ad);
        for (uint32_t i = 1; i < frame && DecodeNext(b, b->back); ++i) {}
        MovieAudioClear();  // the skipped frames queued their sound
        {
            std::lock_guard<std::mutex> lock(b->wm);
            b->want = true;  // prefetch the target frame
            b->ready = b->done = b->stop = false;
        }
        b->worker = std::thread(Worker, b);
        b->decoded = 0;
        b->eof = false;
        W32(b->guest + 12, frame);
        W32(b->guest + 16, 0);  // like a fresh open: the frame is new
        b->start = std::chrono::steady_clock::now() - std::chrono::microseconds(
            int64_t(double(frame - 1) * double(b->rate_div) / double(b->rate) * 1e6));
    }
#else
    (void)b;
#endif
    Return(c, 0, 3);
}

void k_BinkNextFrame(Ctx* c) {
    uint32_t g = Arg(c, 0);
    if (Bink* b = Find(g)) {
        uint32_t cur = R32(g + 12);
        W32(g + 16, cur);
        if (cur < b->frames && !b->eof) W32(g + 12, cur + 1);
    }
    Return(c, 0, 1);
}

// Nonzero while the next frame is not due yet.
void k_BinkWait(Ctx* c) {
    Bink* b = Find(Arg(c, 0));
    uint32_t r = 0;
    if (b && b->started && !b->paused) {
        uint32_t cur = R32(b->guest + 12);
        double due = double(cur - 1) * double(b->rate_div) / double(b->rate);
        double now = std::chrono::duration<double>(std::chrono::steady_clock::now() - b->start).count();
        r = now < due ? 1 : 0;
    }
    Return(c, r, 1);
}

void k_BinkPause(Ctx* c) {
    if (Bink* b = Find(Arg(c, 0))) {
        bool pause = Arg(c, 1) != 0;
        if (b->paused && !pause) b->start = std::chrono::steady_clock::now() - std::chrono::microseconds(
            int64_t(double(R32(b->guest + 12) - 1) * double(b->rate_div) / double(b->rate) * 1e6));
        b->paused = pause;
    }
    Return(c, 0, 2);
}

// BinkGetRects(bink, flags): number of changed rects; UE3 uploads the planes only when it is > 0 (we always redraw the whole frame).
void k_BinkGetRects(Ctx* c) {
    Bink* b = Find(Arg(c, 0));
    Return(c, b && b->decoded ? 1 : 0, 2);
}
void k_One1(Ctx* c) { Return(c, 1, 1); }
void k_One2(Ctx* c) { Return(c, 1, 2); }
void k_BinkSetSoundTrack(Ctx* c) {  // void BinkSetSoundTrack(u32 total_tracks, u32* track_ids)
    const uint32_t n = Arg(c, 0), ids = Arg(c, 1);
    g_tracks.clear();
    for (uint32_t i = 0; ids && i < n && i < 16; ++i) g_tracks.push_back(R32(ids + 4 * i));
    Return(c, 0, 2);
}
void k_Zero1(Ctx* c) { Return(c, 0, 1); }
void k_Zero3(Ctx* c) { Return(c, 0, 3); }
void k_Zero5(Ctx* c) { Return(c, 0, 5); }
void k_GetError(Ctx* c) { static const uint32_t s = GuestStrdup(""); Return(c, s); }
// BinkOpenXAudio2 hands back the sound system "open" function for BinkSetSoundSystem: any non-null value
void k_OpenXAudio2(Ctx* c) { Return(c, 1, 1); }

const ImportDef kBink[] = {
    {"binkw32.dll", "_BinkOpen@8", k_BinkOpen},
    {"binkw32.dll", "_BinkClose@4", k_BinkClose},
    {"binkw32.dll", "_BinkGetFrameBuffersInfo@8", k_BinkGetFrameBuffersInfo},
    {"binkw32.dll", "_BinkRegisterFrameBuffers@8", k_BinkRegisterFrameBuffers},
    {"binkw32.dll", "_BinkDoFrame@4", k_BinkDoFrame},
    {"binkw32.dll", "_BinkNextFrame@4", k_BinkNextFrame},
    {"binkw32.dll", "_BinkWait@4", k_BinkWait},
    {"binkw32.dll", "_BinkPause@8", k_BinkPause},
    {"binkw32.dll", "_BinkShouldSkip@4", k_Zero1},
    {"binkw32.dll", "_BinkSetSoundTrack@8", k_BinkSetSoundTrack},
     {"binkw32.dll", "_BinkOpenXAudio2@4", k_OpenXAudio2},
    {"binkw32.dll", "_BinkGetError@0", k_GetError}, {"binkw32.dll", "_BinkGetRects@8", k_BinkGetRects},
    {"binkw32.dll", "_BinkGetKeyFrame@12", k_Zero3}, {"binkw32.dll", "_BinkGetRealtime@12", k_Zero3},
    {"binkw32.dll", "_BinkGoto@12", k_BinkGoto}, {"binkw32.dll", "_BinkSetSpeakerVolumes@20", k_Zero5},
    {"binkw32.dll", "_BinkSetSoundSystem@8", k_One2},
    {"binkw32.dll", "_BinkSetIOSize@4", k_One1},
};
ImportRegistrar g_bink(kBink);

}  // namespace

}  // namespace native
