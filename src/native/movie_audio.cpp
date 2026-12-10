// Sound of Bink movies. bink.cpp decodes the audio tracks the game asked for and queues them here as stereo frames;
// an SDL audio device (opened with the first frames) sums the queues into the output. The game's own sound goes
// through XAudio2 (xaudio2.cpp, FAudio), this path is only for movies, which binkw32 plays itself on Windows.
#include <SDL2/SDL.h>

#include <algorithm>
#include <cmath>
#include <deque>
#include <mutex>

#include "win.h"

namespace native {

namespace {

constexpr int kMovieTracks = 4;
std::mutex g_movie_mutex;
std::deque<float> g_movie[kMovieTracks];
struct MovieResampler { double phase = 0; float l = 0, r = 0; } g_movie_rs[kMovieTracks];
SDL_AudioDeviceID g_device = 0;
int g_out_rate = 48000;

void Mix(void*, Uint8* stream, int len) {
    const int frames = len / int(2 * sizeof(float));
    float* out = reinterpret_cast<float*>(stream);
    memset(out, 0, size_t(len));
    std::lock_guard<std::mutex> ml(g_movie_mutex);
    for (auto& q : g_movie) {
        size_t n = std::min(q.size(), size_t(2 * frames));
        for (size_t i = 0; i < n; ++i) out[i] += q[i];
        q.erase(q.begin(), q.begin() + long(n));
    }
    for (int i = 0; i < 2 * frames; ++i) out[i] = out[i] > 1.0f ? 1.0f : out[i] < -1.0f ? -1.0f : out[i];
}

void OpenDevice() {
    if (g_device) return;
    if (SDL_InitSubSystem(SDL_INIT_AUDIO) != 0) {
        Log("movie audio: SDL audio: %s", SDL_GetError());
        return;
    }
    SDL_AudioSpec want{}, have{};
    want.freq = 48000;
    want.format = AUDIO_F32SYS;
    want.channels = 2;
    want.samples = 1024;
    want.callback = Mix;
    g_device = SDL_OpenAudioDevice(nullptr, 0, &want, &have, SDL_AUDIO_ALLOW_FREQUENCY_CHANGE);
    if (!g_device) {
        Log("movie audio: no audio device (%s); movies run silent", SDL_GetError());
        return;
    }
    g_out_rate = have.freq;
    Log("movie audio: SDL audio %d Hz, %d frames per callback", have.freq, have.samples);
    SDL_PauseAudioDevice(g_device, 0);
}

}  // namespace

// Stereo frames of a movie track at `rate`, resampled linearly to the device rate (the interpolation runs on from
// the previous call's last frame). At most 2 s are kept: a movie that runs ahead of the sound drops the oldest.
void MovieAudioPush(int track, const float* st, int frames, int rate) {
    if (track < 0 || track >= kMovieTracks || rate <= 0 || frames <= 0) return;
    std::lock_guard<std::mutex> l(g_movie_mutex);  // also covers OpenDevice: pushes come from one worker per movie
    OpenDevice();
    if (!g_device) return;
    auto& q = g_movie[track];
    auto& rs = g_movie_rs[track];
    const double step = double(rate) / double(g_out_rate);
    for (; rs.phase + 1 < frames; rs.phase += step) {
        const int i = int(std::floor(rs.phase));
        const float f = float(rs.phase - i);
        const float l0 = i < 0 ? rs.l : st[2 * i], r0 = i < 0 ? rs.r : st[2 * i + 1];
        q.push_back(l0 + (st[2 * (i + 1)] - l0) * f);
        q.push_back(r0 + (st[2 * (i + 1) + 1] - r0) * f);
    }
    rs.phase -= frames;
    rs.l = st[2 * (frames - 1)];
    rs.r = st[2 * (frames - 1) + 1];
    const size_t cap = size_t(g_out_rate) * 2 * 2;
    if (q.size() > cap) q.erase(q.begin(), q.begin() + long(q.size() - cap));
}
void MovieAudioClear() {
    std::lock_guard<std::mutex> l(g_movie_mutex);
    for (int t = 0; t < kMovieTracks; ++t) {
        g_movie[t].clear();
        g_movie_rs[t] = MovieResampler{};
    }
}

}  // namespace native
