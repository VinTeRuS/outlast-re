#include <cstdlib>
#include <sys/stat.h>
// USER32 for the native host. The game's main window is the SDL window; other handles are fake values.
#include <SDL2/SDL.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <thread>
#include <cstring>
#include <deque>
#include <map>
#include <mutex>
#include <string>
#include <vector>

#include "win.h"

namespace native {
void ProbeLog(const char* what, int v);  // game_imports.cpp

void ForwardInput(const SDL_Event& e);  // input.cpp
void InjectKey(SDL_Scancode sc, bool down);
void RunAutoplay();  // autoplay.cpp
extern std::atomic<uint64_t> g_frames;  // d3d9.cpp: presented frames
void InitInput();
bool VkDown(uint32_t vk);
extern SDL_Window* g_sdl_window;

namespace {

constexpr uint32_t kMainWindow = 0x00010010u;
uint32_t g_next_window = 0x00010020u;
int g_width = 1280, g_height = 720;
int g_chosen_w, g_chosen_h;  // InitClientSize's result  // client size = render resolution (InitClientSize)
int g_window_w = 0, g_window_h = 0;  // the real window

std::mutex g_mutex;
std::map<std::pair<uint32_t, int32_t>, uint32_t> g_window_longs;
std::map<std::string, uint32_t> g_classes;  // class name -> WNDPROC
std::map<uint32_t, uint32_t> g_window_proc;

// Window classes are found by name or by the atom RegisterClass returned ("#<atom>", as CreateWindowEx gets
// MAKEINTATOM(atom)); both keys point at the same WNDPROC. Called with g_mutex held.
uint32_t g_next_atom = 0xc001u;
uint32_t AddClass(const std::string& name, uint32_t proc) {
    uint32_t atom = g_next_atom++;
    g_classes[name] = proc;
    g_classes["#" + std::to_string(atom)] = proc;
    return atom;
}

#define U(name) void u_##name(Ctx* c)

U(GetForegroundWindow) { Return(c, kMainWindow); }
U(GetClientRect) {
    uint32_t r = Arg(c, 1);
    W32(r, 0);
    W32(r + 4, 0);
    W32(r + 8, uint32_t(g_width));
    W32(r + 12, uint32_t(g_height));
    Return(c, 1, 2);
}
U(GetWindowRect) {
    uint32_t r = Arg(c, 1);
    W32(r, 0);
    W32(r + 4, 0);
    W32(r + 8, uint32_t(g_width));
    W32(r + 12, uint32_t(g_height));
    Return(c, 1, 2);
}
U(GetWindowLongA) {
    std::lock_guard<std::mutex> lock(g_mutex);
    int32_t index = int32_t(Arg(c, 1));
    uint32_t v = g_window_longs[{Arg(c, 0), index}];
    if (index == -4 && !v) v = g_window_proc[Arg(c, 0)];  // GWL_WNDPROC
    Return(c, v, 2);
}
U(SetWindowLongA) {
    std::lock_guard<std::mutex> lock(g_mutex);
    int32_t index = int32_t(Arg(c, 1));
    auto& slot = g_window_longs[{Arg(c, 0), index}];
    uint32_t old = slot;
    if (index == -4) {
        old = g_window_proc[Arg(c, 0)];
        g_window_proc[Arg(c, 0)] = Arg(c, 2);
    }
    slot = Arg(c, 2);
    Return(c, old, 3);
}
U(GetKeyboardLayout) { Return(c, 0x04090409u, 1); }

U(DestroyWindow) { Return(c, 1, 1); }
U(MessageBoxA) {
    Log("MessageBox [%s]: %s", Arg(c, 2) ? Str(Arg(c, 2)) : "", Arg(c, 1) ? Str(Arg(c, 1)) : "");
    // Runtime errors (abort, R60xx) come through here: the return addresses on the guest stack show who failed.
    std::string ret;
    for (uint32_t i = 0; i < 96 && c->esp + 4 * i + 4 <= c->stack_hi; ++i) {
        uint32_t v = R32(c->esp + 4 * i);
        if (v >= g_engine_lo && v < g_engine_hi) {
            char b[16];
            snprintf(b, sizeof b, " %08x", v);
            ret += b;
        }
    }
    Log("  guest stack code addresses:%s", ret.c_str());
    Return(c, 1, 4);  // IDOK
}
U(ShowCursor) {
    static int count = 0;  // Windows' display counter: visible while >= 0
    count += Arg(c, 0) ? 1 : -1;
    ProbeLog("ShowCursor", count);
    Return(c, uint32_t(count), 1);
}
U(GetSystemMetrics) {
    int32_t i = int32_t(Arg(c, 0));
    uint32_t v = i == 0 ? uint32_t(g_width) : i == 1 ? uint32_t(g_height) : 0;  // SM_CXSCREEN / SM_CYSCREEN
    Return(c, v, 1);
}

// ---- windows and the message queue (the game's own window and PeekMessage loop) ----
// The first top-level window the game creates is the SDL window (HostWindow); its window procedure gets the input
// that input.cpp posts, the timers and the quit/activation messages.
constexpr uint32_t kWmCreate = 0x0001, kWmDestroy = 0x0002, kWmSize = 0x0005, kWmActivate = 0x0006,
                   kWmSetFocus = 0x0007, kWmKillFocus = 0x0008, kWmClose = 0x0010, kWmQuit = 0x0012,
                   kWmShowWindow = 0x0018, kWmActivateApp = 0x001c, kWmNcCreate = 0x0081, kWmTimer = 0x0113;

struct Msg {
    uint32_t hwnd, message, wparam, lparam;
};
std::deque<Msg> g_queue;  // under g_mutex
bool g_main_created = false;
struct Timer {
    uint32_t hwnd, id, period_ms, callback;
    std::chrono::steady_clock::time_point due;
};
std::vector<Timer> g_timers;  // under g_mutex
// Windows with an invalid region (InvalidateRect): PeekMessage hands out WM_PAINT for them when nothing else is
// queued, until BeginPaint/ValidateRect (or the dispatch, see DispatchMessageW) validates. A game that draws its frames from
// WM_PAINT invalidates the window on every tick.
std::map<uint32_t, bool> g_paint_pending;  // under g_mutex
void SetPaintPending(uint32_t hwnd, bool pending) {
    std::lock_guard<std::mutex> lock(g_mutex);
    g_paint_pending[hwnd ? hwnd : kMainWindow] = pending;
}
// OUTLASTRE_TRACE_MESSAGES=1: a histogram of dispatched messages every 5000 dispatches, and the PeekMessage calls.
const bool g_trace_messages = getenv("OUTLASTRE_TRACE_MESSAGES") != nullptr;
thread_local bool tl_window_thread = false;  // this thread created a window (its messages are ours)
std::atomic<bool> g_window_thread_known{false};
std::map<uint32_t, uint32_t> g_msg_counts;
uint64_t g_peeks = 0, g_peek_hits = 0;
std::map<uint32_t, uint32_t> g_window_parent;

// Class and window names: an atom, or a UTF-16 string (win.h WideToUtf8).
std::string ClassName(uint32_t a) { return a < 0x10000 ? "#" + std::to_string(a) : WideToUtf8(a); }

uint32_t WindowProc(uint32_t hwnd) {
    std::lock_guard<std::mutex> lock(g_mutex);
    auto it = g_window_proc.find(hwnd);
    return it == g_window_proc.end() ? 0 : it->second;
}

// Sends a message to a window procedure on the calling thread (SendMessage semantics).
uint32_t Send(uint32_t hwnd, uint32_t msg, uint32_t wparam, uint32_t lparam) {
    uint32_t proc = WindowProc(hwnd);
    return proc ? GuestCall(proc, {hwnd, msg, wparam, lparam}) : 0;
}

void Post(uint32_t hwnd, uint32_t msg, uint32_t wparam, uint32_t lparam) {
    std::lock_guard<std::mutex> lock(g_mutex);
    g_queue.push_back({hwnd, msg, wparam, lparam});
}

// ignore_focus = 1 (OUTLASTRE_IGNORE_FOCUS): the game never hears that its window lost focus, so it keeps running in
// the background (tests on a desktop that is in use).
bool IgnoreFocus() {
    static const bool ignore = SettingInt("ignore_focus", 0) != 0;
    return ignore;
}

// OUTLASTRE_INPUT="<frame>:<SDL key name>,<frame>:click:<x>,<y>,...": scripted input for tests. A key is held for 5
// frames; a click goes to client coordinates (left button down and up on consecutive frames).
// "wait:<text>" pauses the script until a log line contains <text>; the frames after it count from that moment.
struct Scripted {
    uint64_t frame;
    SDL_Scancode key;
    int x, y;  // click when key == SDL_SCANCODE_UNKNOWN
    std::string wait;  // non-empty: a wait entry
};
std::mutex g_wait_mutex;
std::string g_wait_text;  // the wait being watched for, empty when none
bool g_wait_hit = false;
std::vector<Scripted> LoadScript() {
    std::vector<Scripted> out;
    const char* spec = getenv("OUTLASTRE_INPUT");
    if (!spec) return out;
    std::string all(spec);
    size_t pos = 0;
    while (pos < all.size()) {
        size_t colon = all.find(':', pos);
        if (colon == std::string::npos) break;
        uint64_t frame = strtoull(all.c_str() + pos, nullptr, 10);
        if (all.compare(pos, 5, "wait:") == 0) {
            size_t comma = all.find(',', pos);
            out.push_back({0, SDL_SCANCODE_UNKNOWN, 0, 0, all.substr(pos + 5, comma == std::string::npos ? std::string::npos : comma - pos - 5)});
            pos = comma == std::string::npos ? all.size() : comma + 1;
        } else if (all.compare(colon + 1, 6, "click:") == 0) {
            int x = 0, y = 0;
            sscanf(all.c_str() + colon + 7, "%d,%d", &x, &y);
            out.push_back({frame, SDL_SCANCODE_UNKNOWN, x, y});
            size_t comma = all.find(',', all.find(',', colon + 7) + 1);
            pos = comma == std::string::npos ? all.size() : comma + 1;
        } else {
            size_t comma = all.find(',', colon);
            std::string key = all.substr(colon + 1, comma == std::string::npos ? std::string::npos : comma - colon - 1);
            out.push_back({frame, SDL_GetScancodeFromName(key.c_str()), 0, 0});
            pos = comma == std::string::npos ? all.size() : comma + 1;
        }
    }
    return out;
}
// While a scripted click runs, the cursor and the left button read back as the script sets them (GetCursorPos,
// GetAsyncKeyState), not from the real mouse.
struct { bool active = false, down = false; int x = 0, y = 0; } g_script_mouse;
}  // namespace
// Called by Log() for every line: releases a pending wait entry.
void ScriptLogLine(const char* line) {
    std::lock_guard<std::mutex> lock(g_wait_mutex);
    if (!g_wait_text.empty() && strstr(line, g_wait_text.c_str())) g_wait_hit = true;
}
namespace {
void RunScript() {
    static std::vector<Scripted> script = LoadScript();
    static uint64_t last = ~0ull;
    if (script.empty()) return;
    uint64_t frame = g_frames.load(std::memory_order_relaxed);
    if (frame == last) return;
    if (frame % 500 == 0) Log("script: message pump at frame %llu, queue %zu", (unsigned long long)frame, g_queue.size());
    last = frame;
    // Each step fires once, at the first message pump at or after its frame: the game does not pump every frame.
    static std::vector<int> done(script.size(), 0);
    static uint64_t base = 0;  // frame of the last wait that matched; entry frames count from here
    for (size_t k = 0; k < script.size(); ++k) {
        const Scripted& s = script[k];
        if (!s.wait.empty()) {
            if (done[k] == 2) continue;
            // Watch only once everything before it has finished, so a line logged earlier does not count.
            for (size_t j = 0; j < k; ++j)
                if (done[j] != 2 && done[j] != 4) return;
            // Log() takes g_wait_mutex through ScriptLogLine, so log outside it (and before arming: the line quotes the text).
            if (done[k] == 0) {
                Log("script: frame %llu waiting for '%s'", (unsigned long long)frame, s.wait.c_str());
                std::lock_guard<std::mutex> lock(g_wait_mutex);
                g_wait_text = s.wait, g_wait_hit = false, done[k] = 1;
            } else {
                bool hit;
                { std::lock_guard<std::mutex> lock(g_wait_mutex); hit = g_wait_hit; if (hit) g_wait_text.clear(); }
                if (hit) base = frame, done[k] = 2, Log("script: frame %llu wait matched", (unsigned long long)frame);
            }
            if (done[k] != 2) return;  // later entries are blocked
            continue;
        }
        if (frame < base + s.frame) continue;
        const uint64_t t = frame - base - s.frame;
        if (s.key != SDL_SCANCODE_UNKNOWN) {
            if (done[k] == 0) InjectKey(s.key, true), done[k] = 1, Log("script: frame %llu key %d down", (unsigned long long)frame, int(s.key));
            else if (done[k] == 1 && t >= 5) InjectKey(s.key, false), done[k] = 2;
        } else if (done[k] < 4) {
            // Hover first, press 10 frames later, release 10 frames after that (the UI reacts per frame).
            uint32_t lp = uint32_t(s.y) << 16 | uint32_t(s.x & 0xffff);
            g_script_mouse.active = true;
            g_script_mouse.x = s.x;
            g_script_mouse.y = s.y;
            if (done[k] == 0) Post(kMainWindow, 0x0200, 0, lp), done[k] = 1;                        // WM_MOUSEMOVE
            else if (done[k] == 1 && t >= 10) Post(kMainWindow, 0x0201, 1, lp), done[k] = 2;        // WM_LBUTTONDOWN
            else if (done[k] == 2 && t >= 20) Post(kMainWindow, 0x0202, 0, lp), done[k] = 3;        // WM_LBUTTONUP
            else if (done[k] == 3 && t >= 30) done[k] = 4;
            g_script_mouse.down = done[k] == 2;
        }
    }
}

// SDL events become posted messages; called from PeekMessage on the game's thread.
void PumpSdl() {
    RunScript();
    RunAutoplay();
    SDL_Event e;
    while (SDL_PollEvent(&e)) {
        if (e.type == SDL_QUIT || e.type == SDL_APP_TERMINATING) {
            Post(kMainWindow, kWmClose, 0, 0);
        } else if (e.type == SDL_WINDOWEVENT) {
            if (e.window.event == SDL_WINDOWEVENT_FOCUS_GAINED) {
                Post(kMainWindow, kWmActivateApp, 1, 0);
                Post(kMainWindow, kWmActivate, 1, 0);
                Post(kMainWindow, kWmSetFocus, 0, 0);
            } else if (e.window.event == SDL_WINDOWEVENT_FOCUS_LOST && !IgnoreFocus()) {
                Post(kMainWindow, kWmActivate, 0, 0);
                Post(kMainWindow, kWmActivateApp, 0, 0);
                Post(kMainWindow, kWmKillFocus, 0, 0);
            }
        } else {
            ForwardInput(e);
        }
    }
    auto now = std::chrono::steady_clock::now();
    std::lock_guard<std::mutex> lock(g_mutex);
    for (Timer& t : g_timers) {
        if (now >= t.due) {
            g_queue.push_back({t.hwnd, kWmTimer, t.id, t.callback});
            t.due = now + std::chrono::milliseconds(t.period_ms ? t.period_ms : 1);
        }
    }
}

uint32_t CreateWindowCommon(uint32_t exstyle, const std::string& cls, uint32_t name, uint32_t style, int32_t x,
                            int32_t y, int32_t w, int32_t h, uint32_t parent, uint32_t menu, uint32_t inst,
                            uint32_t param) {
    uint32_t hwnd;
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        bool child = (style & 0x40000000u) != 0;  // WS_CHILD
        if (!child && !g_main_created) {
            hwnd = kMainWindow;
            g_main_created = true;
        } else {
            hwnd = g_next_window;
            g_next_window += 4;
        }
        g_window_proc[hwnd] = g_classes[cls];
        g_window_parent[hwnd] = parent;
    }
    Log("CreateWindowEx(%s, style %08x) -> %08x, wndproc %08x", cls.c_str(), style, hwnd, WindowProc(hwnd));
    // CREATESTRUCT for WM_NCCREATE/WM_CREATE: games keep `this` from lpCreateParams.
    uint32_t cs = HeapAlloc(48);
    W32(cs + 0, param);
    W32(cs + 4, inst);
    W32(cs + 8, menu);
    W32(cs + 12, parent);
    W32(cs + 16, uint32_t(h));
    W32(cs + 20, uint32_t(w));
    W32(cs + 24, uint32_t(y));
    W32(cs + 28, uint32_t(x));
    W32(cs + 32, style);
    W32(cs + 36, name);
    W32(cs + 40, 0);
    W32(cs + 44, exstyle);
    if (!Send(hwnd, kWmNcCreate, 0, cs) && WindowProc(hwnd)) {
        Log("CreateWindowEx: WM_NCCREATE refused");
    }
    Send(hwnd, kWmCreate, 0, cs);
    HeapFree(cs);
    if (hwnd == kMainWindow) {
        Send(hwnd, kWmSize, 0, uint32_t(g_height) << 16 | uint32_t(g_width));
        InitInput();
    }
    return hwnd;
}

U(RegisterClassExW) {
    uint32_t wc = Arg(c, 0);
    std::string n = ClassName(R32(wc + 40));
    std::lock_guard<std::mutex> lock(g_mutex);
    Return(c, AddClass(n, R32(wc + 8)), 1);
}
U(CreateWindowExW) {
    tl_window_thread = true;
    g_window_thread_known = true;
    uint32_t r = CreateWindowCommon(Arg(c, 0), ClassName(Arg(c, 1)), Arg(c, 2), Arg(c, 3), int32_t(Arg(c, 4)),
                                    int32_t(Arg(c, 5)), int32_t(Arg(c, 6)), int32_t(Arg(c, 7)), Arg(c, 8), Arg(c, 9),
                                    Arg(c, 10), Arg(c, 11));
    if (r == kMainWindow) {  // Windows activates a new top-level window; without a window manager SDL never says so
        Post(kMainWindow, kWmActivateApp, 1, 0);
        Post(kMainWindow, kWmActivate, 1, 0);
        Post(kMainWindow, kWmSetFocus, 0, 0);
    }
    Return(c, r, 12);
}
// PeekMessage(MSG*, hwnd, min, max, remove): MSG = hwnd, message, wParam, lParam, time, pt.
void PeekCommon(Ctx* c) {
    // Window messages belong to the thread that created the window, as on Windows: another thread's GetMessage loop
    // (UE3 has one) must not eat the main window's input. Other threads have no messages of their own here.
    if (g_window_thread_known && !tl_window_thread) {
        Return(c, 0, 5);
        return;
    }
    PumpSdl();
    ++g_peeks;
    if (g_trace_messages && (g_peeks % 200000) == 0)
        Log("PeekMessage: %llu calls, %llu with a message, %zu timers, queue %zu", (unsigned long long)g_peeks,
            (unsigned long long)g_peek_hits, g_timers.size(), g_queue.size());
    uint32_t out = Arg(c, 0), filter_lo = Arg(c, 2), filter_hi = Arg(c, 3);
    bool remove = (Arg(c, 4) & 1) != 0;
    std::lock_guard<std::mutex> lock(g_mutex);
    for (auto it = g_queue.begin(); it != g_queue.end(); ++it) {
        if ((filter_lo || filter_hi) && (it->message < filter_lo || it->message > filter_hi)) continue;
        W32(out, it->hwnd);
        W32(out + 4, it->message);
        W32(out + 8, it->wparam);
        W32(out + 12, it->lparam);
        W32(out + 16, uint32_t(SDL_GetTicks()));
        W32(out + 20, 0);
        W32(out + 24, 0);
        if (g_trace_messages && it->message >= 0x100 && it->message <= 0x20e)
            Log("peek %04x remove %d filter %x-%x hwnd %08x, caller %08x", it->message, int(remove), filter_lo, filter_hi,
                Arg(c, 1), R32(c->esp));
        if (remove) g_queue.erase(it);
        ++g_peek_hits;
        Return(c, 1, 5);
        return;
    }
    uint32_t want = Arg(c, 1);
    bool paint_wanted = !(filter_lo || filter_hi) || (0x000f >= filter_lo && 0x000f <= filter_hi);
    for (auto& [hwnd, pending] : g_paint_pending) {
        if (!pending || !paint_wanted || (want && want != hwnd)) continue;
        W32(out, hwnd);
        W32(out + 4, 0x000f);  // WM_PAINT
        W32(out + 8, 0);
        W32(out + 12, 0);
        W32(out + 16, uint32_t(SDL_GetTicks()));
        W32(out + 20, 0);
        W32(out + 24, 0);
        ++g_peek_hits;
        Return(c, 1, 5);
        return;
    }
    Return(c, 0, 5);
}
U(PeekMessageW) { PeekCommon(c); }
U(TranslateMessage) { Return(c, 0, 1); }  // WM_CHAR comes from SDL text input (input.cpp)
U(DispatchMessageW) {
    uint32_t m = Arg(c, 0);
    uint32_t hwnd = R32(m), msg = R32(m + 4), wparam = R32(m + 8), lparam = R32(m + 12);
    if (g_trace_messages && ++g_msg_counts[msg] && (g_msg_counts[msg] % 5000) == 0) {
        std::string h;
        for (auto& [k, v] : g_msg_counts) h += " " + std::to_string(k) + ":" + std::to_string(v);
        Log("messages (peeks %llu, hits %llu):%s", (unsigned long long)g_peeks, (unsigned long long)g_peek_hits,
            h.c_str());
    }
    if (g_trace_messages && msg >= 0x100 && msg <= 0x20e)  // keyboard and mouse: each one
        Log("dispatch %04x hwnd %08x wparam %08x lparam %08x -> wndproc", msg, hwnd, wparam, lparam);
    if (msg == kWmTimer && lparam) {
        GuestCall(lparam, {hwnd, msg, wparam, uint32_t(SDL_GetTicks())});  // TIMERPROC
        Return(c, 0, 1);
        return;
    }
    // A WM_PAINT the window procedure did not validate would come back at once on Windows too; validating on
    // dispatch keeps one frame per InvalidateRect instead of an endless loop.
    if (msg == 0x000f) SetPaintPending(hwnd, false);
    Return(c, Send(hwnd, msg, wparam, lparam), 1);
}
U(PostQuitMessage) {
    Post(0, kWmQuit, Arg(c, 0), 0);
    Return(c, 0, 1);
}
U(DefWindowProcW) {
    uint32_t hwnd = Arg(c, 0), msg = Arg(c, 1);
    uint32_t r = 0;
    if (msg == kWmNcCreate) r = 1;  // creation goes on
    if (msg == kWmClose) Send(hwnd, kWmDestroy, 0, 0);  // DestroyWindow
    if (msg == 0x000f) SetPaintPending(hwnd, false);   // WM_PAINT: DefWindowProc validates
    Return(c, r, 4);
}
// Showing the main window activates it as on Windows (the SDL window had focus before the game's window existed,
// so its focus event went nowhere): WM_SHOWWINDOW, WM_ACTIVATEAPP, WM_ACTIVATE (WA_ACTIVE), WM_SETFOCUS, WM_SIZE and a
// WM_PAINT. Games pause their rendering while they believe they are in the background.
bool g_activated = false;
U(ShowWindow) {
    uint32_t hwnd = Arg(c, 0);
    bool show = Arg(c, 1) != 0;
    if (hwnd == kMainWindow) {
        Send(kMainWindow, kWmShowWindow, show ? 1 : 0, 0);
        if (show && !g_activated) {
            g_activated = true;
            Send(kMainWindow, kWmActivateApp, 1, 0);
            Send(kMainWindow, kWmActivate, 1, 0);
            Send(kMainWindow, kWmSetFocus, 0, 0);
            Send(kMainWindow, kWmSize, 0, uint32_t(g_height) << 16 | uint32_t(g_width));
            Post(kMainWindow, 0x000f, 0, 0);  // WM_PAINT
        }
    }
    Return(c, 0, 2);
}
U(UpdateWindow) { Return(c, 1, 1); }
U(SetWindowPos) { Return(c, 1, 7); }
U(SetWindowTextW) {
    // The game's own title, with the port's credit after it.
    if (Arg(c, 0) == kMainWindow)
        SDL_SetWindowTitle(g_sdl_window, (WideToUtf8(Arg(c, 1)) + " - port by VinTeRuS").c_str());
    Return(c, 1, 2);
}
U(SetFocus) { Return(c, kMainWindow, 1); }
U(SetActiveWindow) { Return(c, kMainWindow, 1); }
U(GetActiveWindow) { Return(c, kMainWindow); }
U(IsIconic) { Return(c, 0, 1); }
U(GetWindowThreadProcessId) {
    if (Arg(c, 1)) W32(Arg(c, 1), 0x1000u);  // GetCurrentProcessId's value (kernel32.cpp)
    Return(c, CurrentThread()->id, 2);
}
U(AdjustWindowRectEx) { Return(c, 1, 4); }  // borderless: the client area is the window
U(ClientToScreen) { Return(c, 1, 2); }
U(ScreenToClient) { Return(c, 1, 2); }
U(GetCursorPos) {
    int x = 0, y = 0;
    SDL_GetMouseState(&x, &y);
    if (g_script_mouse.active) x = g_script_mouse.x, y = g_script_mouse.y;
    W32(Arg(c, 0), uint32_t(x));
    W32(Arg(c, 0) + 4, uint32_t(y));
    Return(c, 1, 1);
}
U(SetCursorPos) {
    ProbeLog("SetCursorPos", int(Arg(c, 0)) * 10000 + int(Arg(c, 1)));
    SDL_WarpMouseInWindow(g_sdl_window, int(Arg(c, 0)), int(Arg(c, 1)));
    Return(c, 1, 2);
}
U(SetCursor) { ProbeLog("SetCursor", Arg(c, 0) != 0); Return(c, 0, 1); }
U(LoadImageW) { Return(c, 0x00040000u, 6); }
U(SetCapture) { ProbeLog("capture", 1); Return(c, 0, 1); }
U(ReleaseCapture) { ProbeLog("capture", 0); Return(c, 1); }
U(BeginPaint) {
    SetPaintPending(Arg(c, 0), false);
    uint32_t ps = Arg(c, 1);  // PAINTSTRUCT: hdc, fErase, rcPaint, ...
    memset(Ptr<void>(ps), 0, 64);
    W32(ps, 0x00050000u);
    W32(ps + 16, uint32_t(g_width));
    W32(ps + 20, uint32_t(g_height));
    Return(c, 0x00050000u, 2);
}
U(EndPaint) { Return(c, 1, 2); }  // BeginPaint validated already
U(InvalidateRect) {
    SetPaintPending(Arg(c, 0), true);
    Return(c, 1, 3);
}
U(GetDC) { Return(c, 0x00050000u, 1); }
U(ReleaseDC) { Return(c, 1, 2); }
constexpr uint32_t kMonitor = 0x00060000u;
U(MonitorFromWindow) { Return(c, kMonitor, 2); }
U(GetProcessWindowStation) { Return(c, 0x00070000u); }
U(GetUserObjectInformationW) {
    // UOI_FLAGS: WSF_VISIBLE, so the game does not think it runs as a service.
    if (Arg(c, 1) == 1 && Arg(c, 2) && Arg(c, 3) >= 12) {
        W32(Arg(c, 2), 0);
        W32(Arg(c, 2) + 4, 0);
        W32(Arg(c, 2) + 8, 1);
    }
    if (Arg(c, 4)) W32(Arg(c, 4), 12);
    Return(c, 1, 5);
}
U(UnhookWindowsHookEx) { Return(c, 1, 1); }
U(CallNextHookEx) { Return(c, 0, 4); }
U(MessageBoxW) {
    Log("MessageBox [%s]: %s", WideToUtf8(Arg(c, 2)).c_str(), WideToUtf8(Arg(c, 1)).c_str());
    Return(c, 1, 4);
}
// Clipboard: none (OpenClipboard fails, so the game never gets further).
U(OpenClipboard) { Return(c, 0, 1); }
U(CloseClipboard) { Return(c, 1); }
U(EmptyClipboard) { Return(c, 0); }
U(GetClipboardData) { Return(c, 0, 1); }
U(SetClipboardData) { Return(c, 0, 2); }
// Key state for VK codes from SDL's keyboard (scancodes through input.cpp's table).
U(GetKeyState) {
    bool down = Arg(c, 0) == 1 && g_script_mouse.active ? g_script_mouse.down : VkDown(Arg(c, 0));
    Return(c, down ? 0xff80u : 0u, 1);
}
U(GetKeyboardState) {
    for (uint32_t vk = 0; vk < 256; ++vk) W8(Arg(c, 0) + vk, VkDown(vk) ? 0x80 : 0);
    Return(c, 1, 1);
}

U(SystemParametersInfoA) {
    uint32_t action = Arg(c, 0), pv = Arg(c, 2);
    if (action == 0x30 && pv) {  // SPI_GETWORKAREA
        W32(pv, 0);
        W32(pv + 4, 0);
        W32(pv + 8, uint32_t(g_width));
        W32(pv + 12, uint32_t(g_height));
    } else if (pv && (action == 0x3a || action == 0x34 || action == 0x32)) {
        // SPI_GETSTICKYKEYS / TOGGLEKEYS / FILTERKEYS: cbSize, dwFlags = 0
        W32(pv + 4, 0);
    }
    Return(c, 1, 4);
}
U(GetMonitorInfoA) {
    uint32_t mi = Arg(c, 1);  // MONITORINFO: cbSize, rcMonitor, rcWork, dwFlags
    for (int k : {4, 20}) {
        W32(mi + k, 0);
        W32(mi + k + 4, 0);
        W32(mi + k + 8, uint32_t(g_width));
        W32(mi + k + 12, uint32_t(g_height));
    }
    W32(mi + 36, 1);  // MONITORINFOF_PRIMARY
    Return(c, 1, 2);
}
U(MapVirtualKeyExA) {
    Return(c, MapVirtualKeyHost(Arg(c, 0), Arg(c, 1)), 3);
}
U(PostMessageA) {
    Post(Arg(c, 0), Arg(c, 1), Arg(c, 2), Arg(c, 3));
    Return(c, 1, 4);
}
U(SetWindowsHookExA) { Return(c, 0x00080000u, 4); }

#undef U

#define E(name) {"user32.dll", #name, u_##name}
const ImportDef kUser32[] = {
    E(SystemParametersInfoA), E(GetMonitorInfoA), E(MapVirtualKeyExA), E(PostMessageA), E(SetWindowsHookExA),
     E(GetForegroundWindow), E(GetClientRect), E(GetWindowRect),
      E(GetKeyboardLayout),
     E(DestroyWindow),   E(MessageBoxA),
      E(ShowCursor), E(GetSystemMetrics),
    E(RegisterClassExW),  E(CreateWindowExW), E(PeekMessageW),  E(TranslateMessage),
    E(DispatchMessageW),   E(PostQuitMessage), E(DefWindowProcW),
     E(ShowWindow), E(UpdateWindow), E(SetWindowPos),  E(SetWindowTextW), E(SetFocus),
    E(SetActiveWindow), E(GetActiveWindow), E(IsIconic),
    E(GetWindowThreadProcessId), E(AdjustWindowRectEx), E(ClientToScreen), E(ScreenToClient), E(GetCursorPos),
    E(SetCursorPos), E(SetCursor),   E(LoadImageW),
    E(SetCapture), E(ReleaseCapture),   E(BeginPaint), E(EndPaint),
    E(InvalidateRect), E(GetDC), E(ReleaseDC),   E(MonitorFromWindow),
       E(GetProcessWindowStation),
    E(GetUserObjectInformationW),  E(UnhookWindowsHookEx), E(CallNextHookEx), E(MessageBoxW),
      E(OpenClipboard), E(CloseClipboard), E(EmptyClipboard),
    E(GetClipboardData), E(SetClipboardData),
     E(GetKeyState),  E(GetKeyboardState),
     {"user32.dll", "SetWindowLongW", u_SetWindowLongA}, {"user32.dll", "GetWindowLongW", u_GetWindowLongA},
};
#undef E
ImportRegistrar g_user32(kUser32);

}  // namespace

uint32_t HostWindow() { return kMainWindow; }

void PostWindowMessage(uint32_t msg, uint32_t wparam, uint32_t lparam) { Post(kMainWindow, msg, wparam, lparam); }

// The engine renders at the size of the window's client area. Setting render_height (Android default by SoC class: 540/720/1080, 0 = the
// real window size elsewhere) makes it render smaller, keeping the window's aspect ratio; DXVK scales the frame to
// the window when presenting.
void ApplyUe3Config(int width, int height);  // ue3_config.cpp
int DeviceTier();                            // ue3_config.cpp: 0 low, 1 upper mid, 2 flagship
void InitClientSize(int window_w, int window_h) {
#ifdef __ANDROID__
    static const int kByTier[] = {540, 720, 1080};  // DeviceTier (ue3_config.cpp): the default size per SoC class
    int rh = SettingInt("render_height", -1);
    if (rh < 0) rh = kByTier[DeviceTier()];  // -1 = the panel's "Авто"
#else
    int rh = SettingInt("render_height", 0);
#endif
    g_window_w = window_w;
    g_window_h = window_h;
    if (rh > 0 && window_h > 0) {
        g_height = rh;
        g_width = (rh * window_w / window_h + 4) & ~7;
        // The game draws at most 16:9 and pillarboxes a wider frame itself: at 20:9 a quarter of every full-screen
        // pass was black bars. With render_max_aspect (16:9 on Android) it renders 16:9 and the bars come from
        // presenting into the middle of the window (PresentRect).
#ifdef __ANDROID__
        const bool limit = SettingInt("render_max_aspect", 1) != 0;
#else
        const bool limit = SettingInt("render_max_aspect", 0) != 0;
#endif
        if (limit && window_w * 9 > window_h * 16) g_width = (rh * 16 / 9 + 4) & ~7;
    } else {
        g_width = window_w;
        g_height = window_h;
    }
    Log("render size %dx%d (window %dx%d)", g_width, g_height, window_w, window_h);
    g_chosen_w = g_width;
    g_chosen_h = g_height;
    ApplyUe3Config(g_width, g_height);  // ResX/ResY and the quality preset into the game's ini, before it reads them
}

// Debug console: a click at client coordinates (hover, press, release; the cursor reads back as the script sets it).
void DebugClick(int x, int y) {
    uint32_t lp = uint32_t(y) << 16 | uint32_t(x & 0xffff);
    g_script_mouse.active = true;
    g_script_mouse.x = x;
    g_script_mouse.y = y;
    g_script_mouse.down = false;
    Post(kMainWindow, 0x0200, 0, lp);
    std::this_thread::sleep_for(std::chrono::milliseconds(120));
    g_script_mouse.down = true;
    Post(kMainWindow, 0x0201, 1, lp);
    std::this_thread::sleep_for(std::chrono::milliseconds(120));
    g_script_mouse.down = false;
    Post(kMainWindow, 0x0202, 0, lp);
    std::this_thread::sleep_for(std::chrono::milliseconds(120));
    g_script_mouse.active = false;
}

void SetClientSize(int w, int h) {
    g_width = w;
    g_height = h;
}

// The size from the settings panel (render_height): the game's own video menu saved 1280x720 once and then won on
// every start (the device reset to it moved the client size). The panel is the one place the size is chosen.
void ChosenSize(int* w, int* h) {
    *w = g_chosen_w;
    *h = g_chosen_h;
}

void WindowBufferSize(int* w, int* h) {
    *w = g_window_w;
    *h = g_window_h;
}

void ClientSize(int* w, int* h) {
    *w = g_width;
    *h = g_height;
}

// Where the frame goes in the window: the whole window, or a centred area of the frame's aspect ratio when the window
// is wider (render_max_aspect). False: the whole window.
bool PresentRect(int* x, int* y, int* w, int* h) {
    static const bool fill = SettingInt("screen_fill", 0) != 0;  // "Экран: Растянуть": the 16:9 frame stretched over the window
    if (fill) return false;
    if (g_window_w <= 0 || g_window_h <= 0 || g_width <= 0 || g_height <= 0) return false;
    if (std::abs(g_window_w * g_height - g_window_h * g_width) * 100 < g_window_h * g_width) return false;  // <1% off
    if (g_window_w * g_height > g_window_h * g_width) {  // wider window: bars left and right
        *h = g_window_h;
        *w = g_window_h * g_width / g_height;
        *x = (g_window_w - *w) / 2;
        *y = 0;
    } else {
        *w = g_window_w;
        *h = g_window_w * g_height / g_width;
        *x = 0;
        *y = (g_window_h - *h) / 2;
    }
    return true;
}

}  // namespace native
