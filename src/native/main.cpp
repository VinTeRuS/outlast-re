// Native host entry point: replaces Windows' process startup for OLGame.exe. Maps the exe into guest memory at its
// preferred base, gives the main thread its TEB and static TLS, runs the TLS callbacks and then the exe's own entry
// point (the MSVC CRT startup, which calls WinMain). From there the game drives itself: it creates its window,
// runs its message loop (user32.cpp turns SDL events into window messages) and ends through ExitProcess.
#include <SDL2/SDL.h>
#include <SDL2/SDL_main.h>
#ifdef __ANDROID__
#include <SDL2/SDL_syswm.h>  // not on the desktop: X11's headers clash with the runtime's names
#include <android/native_window.h>
#endif  // Android: main() becomes SDL_main, called by SDLActivity
#include <dirent.h>
#include <dlfcn.h>
#include <sched.h>
#include <sys/resource.h>
#include <sys/sysinfo.h>
#include <pthread.h>
#include <signal.h>
#include <ucontext.h>
#include <unwind.h>
#include <unistd.h>
#ifdef __ANDROID__
#include <android/log.h>
#include <jni.h>
#include <sys/system_properties.h>
#endif

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cerrno>
#include <cstdarg>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "guest.h"
#include "tso_fault.h"
#include "win.h"

namespace native {

const char* g_game_dir = nullptr;
const char* g_data_dir = nullptr;  // Android: the app's external files folder (logs, ini, saves)

namespace {
std::mutex g_log_mutex;
FILE* g_log = nullptr;

// The lines a crash report repeats: the last engine log lines (UE3's Launch.log is mirrored as "ue3:"), the last
// exception texts and the GPU/driver lines. Fixed buffers: the crash handler reads them without the lock.
template <int N>
struct Ring {
    char line[N][320];
    unsigned count = 0;
    void Add(const char* s) {
        snprintf(line[count++ % N], sizeof line[0], "%.*s", int(sizeof line[0]) - 1, s);
    }
    template <typename F>
    void Each(F f) const {
        for (unsigned i = count > N ? count - N : 0; i < count; ++i) f(line[i % N]);
    }
};
Ring<50> g_ue3_ring;
Ring<8> g_exc_ring;
Ring<8> g_gpu_ring;
char g_device_line[512] = "crash: device unknown";
}  // namespace

[[noreturn]] void StartupFailure(const char* what);

void ScriptLogLine(const char* line);  // user32.cpp
void Log(const char* fmt, ...) {
    char buf[2304];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    {
    std::lock_guard<std::mutex> lock(g_log_mutex);
#ifdef __ANDROID__
    __android_log_write(ANDROID_LOG_INFO, "outlastre", buf);
#else
    fprintf(stderr, "%s\n", buf);
#endif
    if (g_log) {
        fprintf(g_log, "%s\n", buf);
        fflush(g_log);
    }
    ScriptLogLine(buf);
    if (!strncmp(buf, "ue3:", 4)) {
        g_ue3_ring.Add(buf);
    } else if (strstr(buf, "xception") || strstr(buf, "what():") || strstr(buf, "thrown text")) {
        g_exc_ring.Add(buf);
    } else if (!strncmp(buf, "vulkan: ", 8) && !strstr(buf, "extensions") && !strstr(buf, "logcat")) {
        g_gpu_ring.Add(buf);
    }
    }
    // Fatal engine error: tell the player instead of crashing silently (outside the lock, it logs).
    static std::atomic<bool> fatal_shown{false};
    const char* err = !strncmp(buf, "ue3:", 4) ? strstr(buf, "appError called: ") : nullptr;
    if (err && !fatal_shown.exchange(true)) {
        std::string msg = err + strlen("appError called: ");
        if (msg.find("Failed to load package") != std::string::npos)
            msg += "\n\nSome game files are missing: copy the whole game folder from the PC again.";
        const size_t q = msg.find("load shader file '"), end = msg.rfind('\'');
        if (q != std::string::npos && end > q + 18)
            msg += "\n\nCopy Engine/Shaders/Binaries/" + msg.substr(q + 18, end - q - 18) +
                   ".bin from the PC again: it is missing or damaged.";
        StartupFailure(msg.c_str());
    }
}

void VulkanDriverAbandon();  // vulkan_driver.cpp
void VulkanDriverCrashed();

namespace {

// Crash report: the fault and the faulting code's library + offset go to the log (and logcat), then the previous
// handler (Android's debuggerd) takes over. Without it a crash on a user's phone just cuts the log off. Formatting
// is not strictly async-signal-safe, which is acceptable for a process that is dying anyway.
struct sigaction g_old_actions[32];

void CrashWrite(const char* text) {
#ifdef __ANDROID__
    __android_log_write(ANDROID_LOG_ERROR, "outlastre", text);
#else
    write(2, text, strlen(text));
    write(2, "\n", 1);
#endif
    if (g_log) {
        int fd = fileno(g_log);
        write(fd, text, strlen(text));
        write(fd, "\n", 1);
        fsync(fd);
    }
}

void DescribeAddress(char* out, size_t size, const char* what, uintptr_t address) {
    Dl_info info{};
    if (address && dladdr(reinterpret_cast<void*>(address), &info) && info.dli_fname) {
        const char* lib = strrchr(info.dli_fname, '/');
        // Recompiled functions are named f_<guest address>: tools/syms.py gives the engine function for it. The module
        // offset also works with addr2line on the unstripped libmain.so.
        snprintf(out, size, "crash: %s %#lx = %s+%#lx (%s+%#lx)", what, (unsigned long)address, lib ? lib + 1 : info.dli_fname,
                 (unsigned long)(address - reinterpret_cast<uintptr_t>(info.dli_fbase)),
                 info.dli_sname ? info.dli_sname : "?",
                 info.dli_saddr ? (unsigned long)(address - reinterpret_cast<uintptr_t>(info.dli_saddr)) : 0ul);
    } else {
        snprintf(out, size, "crash: %s %#lx", what, (unsigned long)address);
    }
}

#if defined(__aarch64__)
// Generated code built with RECOMP_TSO_FAULT faults on unaligned data: do the access here and go on behind it.
bool EmulateUnaligned(siginfo_t* info, void* context) {
    if (info->si_code != BUS_ADRALN) return false;
    auto& mc = static_cast<ucontext_t*>(context)->uc_mcontext;
    uint32_t insn;
    memcpy(&insn, reinterpret_cast<void*>(mc.pc), 4);
    if (!RecompTsoEmulate(insn, reinterpret_cast<uint64_t*>(mc.regs), mc.sp)) return false;
    // Every fault costs microseconds: functions that show up here often belong into UNALIGNED (tools/recomp/game.py).
    // The log is safe to use, only guest code gets here.
    static std::atomic<uint64_t> count{0};
    const uint64_t n = count.fetch_add(1, std::memory_order_relaxed) + 1;
    if ((n & (n - 1)) == 0) {
        char line[512];
        DescribeAddress(line, sizeof(line), "pc", mc.pc);
        Log("unaligned access %llu, %s", (unsigned long long)n, line + strlen("crash: "));
    }
    // Each instruction that got here 1000 times once: the powers of two above only show the busiest one.
    static struct { uint64_t pc; uint32_t hits; } seen[256];
    auto& slot = seen[(mc.pc >> 2) % 256];
    if (slot.pc != mc.pc) slot = {mc.pc, 0};
    if (++slot.hits == 1000) {
        char line[512];
        DescribeAddress(line, sizeof(line), "pc", mc.pc);
        Log("unaligned access, 1000 times: %s", line + strlen("crash: "));
    }
    mc.pc += 4;
    return true;
}
#endif

void OnCrash(int sig, siginfo_t* info, void* context) {
#if defined(__aarch64__)
    if (sig == SIGBUS && EmulateUnaligned(info, context)) return;
#endif
    VulkanDriverCrashed();  // a crash before the driver is confirmed: auto mode avoids Turnip next time
    char line[512];
    snprintf(line, sizeof(line), "crash: signal %d (%s) code %d addr %p on tid %d", sig, strsignal(sig), info->si_code,
             info->si_addr, int(gettid()));
    CrashWrite(line);
#if defined(__aarch64__)
    const auto& mc = static_cast<ucontext_t*>(context)->uc_mcontext;
    DescribeAddress(line, sizeof(line), "pc", mc.pc);
    CrashWrite(line);
    DescribeAddress(line, sizeof(line), "lr", mc.regs[30]);
    CrashWrite(line);
#elif defined(__x86_64__)
    DescribeAddress(line, sizeof(line), "pc", static_cast<ucontext_t*>(context)->uc_mcontext.gregs[REG_RIP]);
    CrashWrite(line);
#endif
    // The callers: for abort() the pc and lr above are both in libc, the caller that gave up is further up.
    struct Walk {
        char* line;
        size_t size;
        int depth;
        char guest[24];  // the innermost recompiled engine function on the stack
    } walk = {line, sizeof(line), 0, ""};
    _Unwind_Backtrace(
        [](_Unwind_Context* ctx, void* arg) -> _Unwind_Reason_Code {
            auto* w = static_cast<Walk*>(arg);
            uintptr_t pc = _Unwind_GetIP(ctx);
            if (!pc || w->depth >= 24) return _URC_END_OF_STACK;
            char what[16];
            snprintf(what, sizeof(what), "#%02d", w->depth++);
            DescribeAddress(w->line, w->size, what, pc);
            CrashWrite(w->line);
            Dl_info info{};
            if (!w->guest[0] && dladdr(reinterpret_cast<void*>(pc), &info) && info.dli_sname && !strncmp(info.dli_sname, "f_", 2))
                snprintf(w->guest, sizeof w->guest, "%s", info.dli_sname);
            return _URC_NO_REASON;
        },
        &walk);
#if defined(__aarch64__)
    {   // The faulting thread's frame-pointer chain: on some phones the unwinder above stops at the signal frame
        // (libsigchain, sigreturn), so a crash in SDL or libc showed no caller. Only frames inside this thread's stack.
        pthread_attr_t a;
        void* lo = nullptr;
        size_t size = 0;
        if (pthread_getattr_np(pthread_self(), &a) == 0) {
            pthread_attr_getstack(&a, &lo, &size);
            pthread_attr_destroy(&a);
        }
        const uintptr_t slo = reinterpret_cast<uintptr_t>(lo), shi = slo + size;
        uintptr_t fp = mc.regs[29];
        for (int d = 0; d < 24 && fp >= slo && fp + 16 <= shi && !(fp & 7); ++d) {
            const uintptr_t* f = reinterpret_cast<const uintptr_t*>(fp);
            const uintptr_t ret = f[1] & 0x0000ffffffffffffull;  // without a pointer-auth code or tag
            if (!ret) break;
            char what[16];
            snprintf(what, sizeof(what), "fp#%02d", d);
            DescribeAddress(line, sizeof(line), what, ret);
            CrashWrite(line);
            Dl_info info{};
            if (!walk.guest[0] && dladdr(reinterpret_cast<void*>(ret), &info) && info.dli_sname && !strncmp(info.dli_sname, "f_", 2))
                snprintf(walk.guest, sizeof walk.guest, "%s", info.dli_sname);
            if (f[0] <= fp) break;  // frames go up the stack
            fp = f[0];
        }
    }
#endif
    snprintf(line, sizeof(line), "crash: guest function %s (tools/syms.py f_<va> gives its name)", walk.guest[0] ? walk.guest : "none on the stack");
    CrashWrite(line);
    CrashWrite(g_device_line);
    g_gpu_ring.Each([](const char* s) { CrashWrite(s); });
    g_exc_ring.Each([](const char* s) { CrashWrite(s); });
    CrashWrite("crash: last engine log lines:");
    g_ue3_ring.Each([](const char* s) { CrashWrite(s); });
    CrashWrite("crash: end of report");
    sigaction(sig, &g_old_actions[sig], nullptr);
    if (info->si_code <= 0) raise(sig);  // sent by kill/tgkill/abort: deliver again; a real fault re-runs on return
}

void InstallCrashHandler() {
    struct sigaction sa {};
    sa.sa_sigaction = OnCrash;
    sa.sa_flags = SA_SIGINFO | SA_ONSTACK;
    sigemptyset(&sa.sa_mask);
    for (int sig : {SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGABRT}) sigaction(sig, &sa, &g_old_actions[sig]);
}

}  // namespace

std::string ArenaUsage();    // memory.cpp

void Fatal(const char* fmt, ...) {
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    Log("FATAL: %s", buf);
    VulkanDriverAbandon();  // not the driver's fault: the next start keeps trying Turnip
    _exit(70);
}

// A start that cannot go on: tell the user and end the process. Returning from main would let SDL run main again in
// the same process, on top of this run's guest memory.
[[noreturn]] void StartupFailure(const char* what) {
    Log("startup failed: %s", what);
    VulkanDriverAbandon();
    std::string msg = std::string(what) + "\n\nDetails are in outlast-native.log.";
    SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "Outlast", msg.c_str(), nullptr);
    _exit(1);
}

uint32_t HostWindow();  // user32.cpp
void InitClientSize(int window_w, int window_h);
void ClientSize(int* w, int* h);  // user32.cpp
void StartDebugConsole();
void StartWatchdog(std::atomic<uint64_t>* frames);  // watchdog.cpp
extern std::atomic<uint64_t> g_frames;  // d3d9.cpp
void InitD3D9Bridge();  // d3d9.cpp
void SelectVulkanDriver();  // vulkan_driver.cpp
void InitInput();  // input.cpp
void StartProfiler();  // profiler.cpp
void ForwardInput(const SDL_Event& e);
void InjectKey(SDL_Scancode sc, bool down);
extern SDL_Window* g_sdl_window;

}  // namespace native


// ---- performance counters and frame limiter (read by the on-screen overlay through JNI) ----
namespace native {
std::atomic<float> g_fps{0}, g_frame_ms{0};
std::atomic<int> g_fps_limit{0};  // 0 = no limit (the swap interval still applies)

}  // namespace native


// big.LITTLE: keep the engine's main thread on the fast cores (every core above the smallest capacity). The scheduler
// usually gets there by itself, but a frame-bound thread that waits on the GPU looks idle to it now and then and
// lands on a small core for a while. Setting big_cores (Android default 1).
#ifdef __ANDROID__
// The fast cores (cpu_capacity above the smallest, as for guest threads in kernel32.cpp): Pixel 6 has X1 1024, A76 507,
// A55 ~160 -> a half-of-largest rule left only the two X1 for main + render + 4 DXVK threads. False when not big.LITTLE.
static bool BigCoreSet(cpu_set_t* set, int* big_out, int* n_out) {
    int caps[64] = {}, max_cap = 0, min_cap = 0, n = 0;
    for (; n < 64; ++n) {
        char path[96];
        snprintf(path, sizeof(path), "/sys/devices/system/cpu/cpu%d/cpu_capacity", n);
        FILE* f = fopen(path, "r");
        if (!f) break;
        if (fscanf(f, "%d", &caps[n]) != 1) caps[n] = 0;
        fclose(f);
        if (caps[n] > max_cap) max_cap = caps[n];
        if (n == 0 || caps[n] < min_cap) min_cap = caps[n];
    }
    if (n == 0 || max_cap == 0) return false;
    CPU_ZERO(set);
    int big = 0;
    for (int i = 0; i < n; ++i) {
        if (caps[i] > min_cap) {
            CPU_SET(i, set);
            ++big;
        }
    }
    *big_out = big;
    *n_out = n;
    return big != 0 && big != n;
}
static bool PinTid(int tid, const char* what) {
    cpu_set_t set;
    int big = 0, n = 0;
    if (!BigCoreSet(&set, &big, &n)) return false;
    int r = sched_setaffinity(tid, sizeof(set), &set);
    native::Log("thread %d%s%s pinned to %d of %d cores%s", tid, what ? " " : "", what ? what : "", big, n, r == 0 ? "" : " (failed)");
    return r == 0;
}
static bool BigCoresAllowed() {
    // battery_saver: the scheduler picks the cores (the biggest ones draw several times the power per clock)
    return native::SettingInt("big_cores", 1) && !native::SettingInt("battery_saver", 0);
}
#endif

void PinToBigCores() {
#ifdef __ANDROID__
    if (BigCoresAllowed()) PinTid(int(gettid()), nullptr);
#endif
}

namespace native { void PerfHintAddThread(int tid); }  // perf_hint.cpp
#ifdef __ANDROID__
static int g_buffer_w, g_buffer_h;  // hw_scale window buffer size, 0 = off
// A surface made after the app comes back from the background starts at the screen size: give it the buffer size
// again, or the swap chain (told DXVK_WINDOW_SIZE) no longer matches it. GameSurface.surfaceChanged, after SDL's.
namespace native {
void ReapplyBufferGeometry() {
    SDL_SysWMinfo info;
    SDL_VERSION(&info.version);
    if (g_buffer_w && native::g_sdl_window && SDL_GetWindowWMInfo(native::g_sdl_window, &info) && info.info.android.window)
        ANativeWindow_setBuffersGeometry(info.info.android.window, g_buffer_w, g_buffer_h, 0);
}
}  // namespace native
#endif
// DXVK's own threads feed the GPU: dxvk-cs records every D3D call the render thread makes into Vulkan commands,
// dxvk-submit/dxvk-queue submit and present. On a small core they starve the GPU between passes (passes of 0-6
// draws that take 0.5-6 ms on the GPU's clock). Called from Present every 2 s until all four are found: each goes on
// the fast cores and into the performance hint session. Setting dxvk_big_cores (Android default 1).
void PinDxvkThreads() {
#ifdef __ANDROID__
    // Called on the UE3 render thread, which bounds the frame (the GPU waits for it): only the biggest cores (X1 on
    // Pixel 6, about twice an A76 per clock) for it. Setting render_top_cores (Android default 1).
    static bool render_pinned = false;
    if (!render_pinned && BigCoresAllowed() && native::SettingInt("render_top_cores", 1)) {
        render_pinned = true;
        int caps[64] = {}, max_cap = 0, n = 0;
        for (; n < 64; ++n) {
            char path[96];
            snprintf(path, sizeof(path), "/sys/devices/system/cpu/cpu%d/cpu_capacity", n);
            FILE* f = fopen(path, "r");
            if (!f) break;
            if (fscanf(f, "%d", &caps[n]) != 1) caps[n] = 0;
            fclose(f);
            if (caps[n] > max_cap) max_cap = caps[n];
        }
        cpu_set_t set;
        CPU_ZERO(&set);
        int top = 0;
        for (int i = 0; i < n; ++i)
            if (max_cap > 0 && caps[i] == max_cap) { CPU_SET(i, &set); ++top; }
        if (top > 0 && top < n) {
            int r = sched_setaffinity(int(gettid()), sizeof(set), &set);
            native::Log("render thread %d pinned to the %d biggest of %d cores%s", int(gettid()), top, n, r == 0 ? "" : " (failed)");
        }
        // the frame waits on this thread and the DXVK threads it feeds: above the default priority like UE3's own
        // raised threads (nice -4 is allowed for apps)
        setpriority(PRIO_PROCESS, id_t(gettid()), -4);
    }
    static const bool on = BigCoresAllowed() && native::SettingInt("dxvk_big_cores", 1);
    static int found = 0, scans = 0;
    static std::vector<int> done;
    if (!on || found >= 4 || scans > 60) return;
    static auto last = std::chrono::steady_clock::now() - std::chrono::seconds(10);
    auto now = std::chrono::steady_clock::now();
    if (now - last < std::chrono::seconds(2)) return;
    last = now;
    ++scans;
    DIR* d = opendir("/proc/self/task");
    if (!d) return;
    while (dirent* e = readdir(d)) {
        int tid = atoi(e->d_name);
        if (tid <= 0 || std::find(done.begin(), done.end(), tid) != done.end()) continue;
        char path[64], name[32] = "";
        snprintf(path, sizeof path, "/proc/self/task/%d/comm", tid);
        if (FILE* f = fopen(path, "r")) {
            if (!fgets(name, sizeof name, f)) name[0] = 0;
            fclose(f);
        }
        name[strcspn(name, "\n")] = 0;
        if (strcmp(name, "dxvk-cs") && strcmp(name, "dxvk-submit") && strcmp(name, "dxvk-queue") && strcmp(name, "dxvk-frame")) continue;
        done.push_back(tid);
        ++found;
        PinTid(tid, name);
        setpriority(PRIO_PROCESS, id_t(tid), -4);
        native::PerfHintAddThread(tid);
    }
    closedir(d);
#endif
}

using namespace native;

// First lines of every log: what a bug report needs about the phone. The GPU and driver lines follow from
// SelectVulkanDriver ("vulkan: ..."); a crash report repeats both.
static void LogHeader() {
    char dev[400];
    struct sysinfo si{};
    const unsigned long long ram_mb = sysinfo(&si) == 0 ? (unsigned long long)si.totalram * si.mem_unit >> 20 : 0;
#ifdef __ANDROID__
    char mfr[PROP_VALUE_MAX] = "", model[PROP_VALUE_MAX] = "", rel[PROP_VALUE_MAX] = "", sdk[PROP_VALUE_MAX] = "",
         soc[PROP_VALUE_MAX] = "", board[PROP_VALUE_MAX] = "", abi[PROP_VALUE_MAX] = "";
    __system_property_get("ro.product.manufacturer", mfr);
    __system_property_get("ro.product.model", model);
    __system_property_get("ro.build.version.release", rel);
    __system_property_get("ro.build.version.sdk", sdk);
    __system_property_get("ro.soc.model", soc);
    __system_property_get("ro.board.platform", board);
    __system_property_get("ro.product.cpu.abi", abi);
    snprintf(dev, sizeof dev, "%s %s, Android %s (API %s), SoC %s / %s, %s, %d cpus, RAM %llu MB", mfr, model, rel, sdk, soc, board,
             abi, int(sysconf(_SC_NPROCESSORS_ONLN)), ram_mb);
#else
    snprintf(dev, sizeof dev, "desktop, %d cpus, RAM %llu MB", int(sysconf(_SC_NPROCESSORS_ONLN)), ram_mb);
#endif
    Log("device: %s", dev);
    snprintf(g_device_line, sizeof g_device_line, "crash: device: %s", dev);
    // The settings in effect: outlastre.ini as written, then the environment overrides.
    bool any = false;
    if (FILE* f = fopen("outlastre.ini", "r")) {
        char line[256];
        while (fgets(line, sizeof line, f)) {
            line[strcspn(line, "\r\n")] = 0;
            if (line[0] && line[0] != '#' && line[0] != ';') Log("settings: %s", line), any = true;
        }
        fclose(f);
    }
    for (char** e = environ; *e; ++e)
        if (!strncmp(*e, "OUTLASTRE_", 10) && strncmp(*e, "OUTLASTRE_CREDIT", 16)) Log("settings (env): %s", *e), any = true;
    if (!any) Log("settings: none (defaults)");
}

#ifdef __ANDROID__
// DXVK and FAudio report errors on stderr, which goes nowhere in an app: forward it to logcat (tag outlastre-err).
static void RedirectStderrToLogcat() {
    static int fds[2];
    if (pipe(fds) != 0) return;
    dup2(fds[1], 2);
    setvbuf(stderr, nullptr, _IOLBF, 0);
    std::thread([] {
        char buf[1024];
        std::string line;
        for (ssize_t n; (n = read(fds[0], buf, sizeof(buf))) > 0;) {
            for (ssize_t i = 0; i < n; ++i) {
                if (buf[i] == '\n') {
                    __android_log_write(ANDROID_LOG_WARN, "outlastre-err", line.c_str());
                    line.clear();
                } else {
                    line += buf[i];
                }
            }
        }
    }).detach();
}
#endif

// The port's credit. On Android the Java side hands over its own copy (SetupActivity.CREDIT); a build where either
// was removed or changed does not start.
constexpr const char* kCredit = "Outlast Android port by VinTeRuS";

int main(int argc, char** argv) {
#ifdef __ANDROID__
    RedirectStderrToLogcat();
    setenv("DXVK_LOG_LEVEL", "info", 0);
    if (const char* credit = getenv("OUTLASTRE_CREDIT"); !credit || strcmp(credit, kCredit) != 0) {
        SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, kCredit,
                                 "This build of the Outlast Android port was modified: the author's credit is missing.\n"
                                 "The port is made by VinTeRuS - t.me/vinterusports",
                                 nullptr);
        return 1;
    }
#endif
    // The game root: the folder with pc/ and edit/ (C:\Game for the guest).
    g_game_dir = argc > 1 ? argv[1] : getenv("OUTLASTRE_GAME");
#ifdef __ANDROID__
    // Logs, outlastre.ini, saves (native_c) and the DXVK caches live in the app's external files folder
    // (/sdcard/Android/data/com.outlastre.game/files); the game is <that folder>/game unless SetupActivity found it
    // elsewhere (OUTLASTRE_GAME).
    static std::string android_game;
    const char* base = SDL_AndroidGetExternalStoragePath();
    if (!base) {
        SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, kCredit, SDL_GetError(), nullptr);
        return 1;
    }
    if (chdir(base) != 0) return 1;
    g_data_dir = base;
    setenv("DXVK_STATE_CACHE_PATH", base, 0);
    setenv("DXVK_LOG_PATH", base, 0);
    // Turnip's disk cache: Android apps have no HOME, so without this Mesa compiles every pipeline again each run (#31:
    // four DXVK shader threads busy inside libvulkan_freedreno the whole session).
    static std::string mesa_cache;
    if (const char* internal = SDL_AndroidGetInternalStoragePath()) {
        mesa_cache = std::string(internal) + "/mesa_shader_cache";
        setenv("MESA_SHADER_CACHE_DIR", mesa_cache.c_str(), 0);
        setenv("MESA_SHADER_CACHE_MAX_SIZE", "1G", 0);
    }
    if (!g_game_dir) {
        android_game = std::string(base) + "/game";
        g_game_dir = android_game.c_str();
    }
    if (std::string exe = std::string(g_game_dir) + "/Binaries/Win32/OLGame.exe"; access(exe.c_str(), R_OK) != 0) {
        std::string msg = "Cannot read " + exe + " (" + strerror(errno) + ").\nCopy the game files there.";
        SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, kCredit, msg.c_str(), nullptr);
        return 1;
    }
#endif
    if (!g_game_dir) {
        fprintf(stderr, "usage: %s <game directory>\n", argv[0]);
        return 2;
    }
    rename("outlast-native.log", "outlast-native.prev.log");  // the previous run's log survives one restart
    g_log = fopen("outlast-native.log", "w");
    InstallCrashHandler();
    Log("%s - build %s %s", kCredit, __DATE__, __TIME__);
    LogHeader();
    InitGuestMemory();
    if (!PageAlloc(kExtraReserve, kPhysxBase)) Fatal("cannot reserve the PhysX address range");
    GuestThread* main_thread = AttachThread(1u << 20);  // the exe's SizeOfStackReserve
    StartProfiler();  // cpu_profile = 1: sampled hot spots in the log
    PinToBigCores();  // the game's main thread runs its whole frame: keep it on the fast cores
    // ADPF: the frame budget from fps_limit (60 when unlimited); Present reports each frame's work (d3d9.cpp).
    {
        int limit = SettingInt("fps_limit", 0);
        PerfHintStart(limit > 0 ? limit : 60);
    }
    InitD3D9Bridge();
    setenv("DXVK_WSI_DRIVER", "SDL2", 0);  // DXVK native: the HWNDs we pass are SDL windows
    SelectVulkanDriver();
    if (SettingInt("present_stats", 0)) setenv("DXVK_PRESENT_STATS", "1", 0);
    if (std::string hud = Setting("dxvk_hud", ""); !hud.empty()) setenv("DXVK_HUD", hud.c_str(), 1);
    // d3d9.freeManagedCopies (the fork's Android default) drops a managed texture's CPU copy after upload, so every
    // later LockRect reads the image back and waits for the GPU to finish the frame: Outlast locks managed textures
    // all frame long (~18 ms of render thread sleep per frame). Keep the copies, except on Qualcomm's own driver
    // (Adreno 710 after a Turnip failure), whose host-visible allocations ran out and crashed the texture upload.
    std::string dc = getenv("OUTLASTRE_QCOM_SYSTEM") ? "" : "d3d9.freeManagedCopies=False";
    if (std::string extra = Setting("dxvk_config", ""); !extra.empty()) dc += (dc.empty() ? "" : ";") + extra;
    for (char& ch : dc) ch = ch == ',' ? ';' : ch;
    setenv("DXVK_CONFIG", dc.c_str(), 0);
    // upscale = 1: the fork's FSR 1 (EASU + RCAS) scales the render size to the swap chain
    if (SettingInt("upscale", 1)) setenv("DXVK_FSR", "1", 0);  // only acts when the render size is below the screen
#ifdef __ANDROID__
    // The fork's Catmull-Rom upscale to the screen took ~3-5 ms of a 300 MHz Mali every frame (14 taps a screen pixel);
    // present_filter = 1 is one bilinear tap, 0 (default) the sharp upscale as before.
    if (SettingInt("present_filter", 0)) setenv("DXVK_PRESENT_BILINEAR", "1", 0);
#endif
    // DXVK's compiler thread count and GPL use are internal to it (not queryable without patching): log what we can set;
    // the perf line's "dxvk-shader" thread group shows the real thread count.
    Log("dxvk: %d cpus, DXVK_CONFIG='%s' (numCompilerThreads/GPL unset = DXVK defaults)", int(sysconf(_SC_NPROCESSORS_ONLN)),
        getenv("DXVK_CONFIG") ? getenv("DXVK_CONFIG") : "");
#ifdef __ANDROID__
    SDL_SetHint(SDL_HINT_ORIENTATIONS, "LandscapeLeft LandscapeRight");
    // PlayStation pads over Bluetooth: SDL's HIDAPI driver needs Bluetooth permissions the app doesn't ask for and can
    // leave a DualShock 4 claimed but dead; Android's own driver (Android 10+) maps them as standard gamepads.
    SDL_SetHint(SDL_HINT_JOYSTICK_HIDAPI_PS4, "0");
    SDL_SetHint(SDL_HINT_JOYSTICK_HIDAPI_PS5, "0");
#endif
    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_EVENTS | SDL_INIT_GAMECONTROLLER) != 0) Fatal("SDL_Init: %s", SDL_GetError());
    // The window exists before the game asks for one: CreateWindowExW hands out this one (user32.cpp).
    g_sdl_window = SDL_CreateWindow("Outlast - port by VinTeRuS", SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED, 1280, 720,
                                    SDL_WINDOW_VULKAN | SDL_WINDOW_RESIZABLE
#ifdef __ANDROID__
                                        | SDL_WINDOW_FULLSCREEN
#endif
    );
    if (!g_sdl_window) Fatal("SDL_CreateWindow: %s", SDL_GetError());
    int window_w, window_h;
    SDL_GetWindowSize(g_sdl_window, &window_w, &window_h);
#ifdef __ANDROID__
    SDL_DisplayMode mode;  // the window becomes the whole screen; its size is not known yet
    if (SDL_GetDesktopDisplayMode(0, &mode) == 0) {
        window_w = mode.w > mode.h ? mode.w : mode.h;  // landscape
        window_h = mode.w > mode.h ? mode.h : mode.w;
    }
#endif
    InitClientSize(window_w, window_h);
#ifdef __ANDROID__
    // Below the screen size the window's buffers take the render size (screen aspect, or 16:9 for Растянуть) and the
    // display hardware scales them to the screen: the GPU no longer runs a full-screen scaling pass every frame
    // (FSR / Catmull-Rom to 2400x1080 cost it 6+ ms on a Mali). The game is told the buffer size, so the swap chain,
    // the client area and the surface all agree. Setting hw_scale (Android default 1).
    // HONOR/HUAWEI compositors scale such buffers twice (only the top-left part of the frame is shown), so skip it there.
    char hw_mfr[PROP_VALUE_MAX] = "";
    __system_property_get("ro.product.manufacturer", hw_mfr);
    // DXVK 1.9/1.10 size their swap chain from the surface (the screen), not the buffers: the display then shows only
    // the buffer-sized top-left part of each frame, magnified (outlast-re #17).
    const bool legacy_dxvk = getenv("OUTLASTRE_DXVK19") || getenv("OUTLASTRE_DXVK110");
    const bool bad_scaler = strcasecmp(hw_mfr, "HONOR") == 0 || strcasecmp(hw_mfr, "HUAWEI") == 0 || legacy_dxvk;
    if (bad_scaler && SettingInt("hw_scale", 1))
        Log("window buffers: kept at the screen size (%s, its scaling shows the top-left part only, outlast-re #10/#17)",
            legacy_dxvk ? "DXVK 1.x" : hw_mfr);
    if (!bad_scaler && SettingInt("hw_scale", 1)) {
        int rw, rh;
        ClientSize(&rw, &rh);
        const bool fill = SettingInt("screen_fill", 0) != 0;
        int bh = rh, bw = fill ? rw : (rh * window_w / window_h + 1) & ~1;
        SDL_SysWMinfo info;
        SDL_VERSION(&info.version);
        if (bh < window_h && SDL_GetWindowWMInfo(g_sdl_window, &info) && info.info.android.window) {
            int r = ANativeWindow_setBuffersGeometry(info.info.android.window, bw, bh, 0);
            Log("window buffers %dx%d, scaled to the %dx%d screen by the display%s", bw, bh, window_w, window_h, r == 0 ? "" : " (failed)");
            if (r == 0) {
                g_buffer_w = bw, g_buffer_h = bh;
                InitClientSize(bw, bh);
                setenv("DXVK_WINDOW_SIZE", (std::to_string(bw) + "x" + std::to_string(bh)).c_str(), 1);  // wsi_window_sdl2.cpp
            }
        }
    }
#endif
    StartDebugConsole();

    std::string exe = std::string(g_game_dir) + "/Binaries/Win32/OLGame.exe";
    if (!LoadImage(exe.c_str(), &g_engine, kEngineBase)) StartupFailure("Cannot load OLGame.exe.");
    g_engine_lo = g_engine.base;
    g_engine_hi = g_engine.base + g_engine.size;
    SetupStaticTls(main_thread);  // the main thread was attached before the exe (and its TLS template) existed

    RecompLookup(0);  // builds the function table now, while this is the only guest thread
    StartWatchdog(&g_frames);  // counted by Present (d3d9.cpp)
    // TLS callbacks (DLL_PROCESS_ATTACH), as the Windows loader runs them before the entry point.
    for (uint32_t cb = g_static_tls.callbacks; cb && R32(cb); cb += 4) {
        Log("TLS callback %08x", R32(cb));
        GuestCall(R32(cb), {g_engine.base, 1, 0});
    }
    Log("entry point %08x", g_engine.entry);
    g_main_tid.store(uint32_t(gettid()), std::memory_order_relaxed);
    uint32_t code = GuestCall(g_engine.entry, {});
    // The CRT startup normally leaves through ExitProcess; returning means it gave up.
    Log("entry point returned %u", code);
    return int(code);
}
