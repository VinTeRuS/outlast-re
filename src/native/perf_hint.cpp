// Android Dynamic Performance Framework (APerformanceHint, Android 13+): the main and render threads report how
// long each frame's work took against the frame budget, so the system raises CPU clocks only when a frame would
// miss it and lowers them when there is headroom - most of the battery a game burns goes to clocks above what it
// needs. Loaded at run time (libmain targets API 26); a no-op where unavailable. Setting perf_hint=0 disables it.
#include "guest.h"

#ifdef __ANDROID__
#include <dlfcn.h>
#include <unistd.h>

#include <mutex>
#include <type_traits>
#include <vector>

namespace native {

namespace {

struct APerformanceHintManager;
struct APerformanceHintSession;
struct AWorkDuration;

struct Api {
    APerformanceHintManager* (*getManager)();
    APerformanceHintSession* (*createSession)(APerformanceHintManager*, const int32_t*, size_t, int64_t);
    int (*updateTarget)(APerformanceHintSession*, int64_t);
    int (*reportActual)(APerformanceHintSession*, int64_t);
    int (*setThreads)(APerformanceHintSession*, const int32_t*, size_t);  // API 34
    // API 35: CPU and GPU time apart, so the power HAL can raise the GPU clock when the GPU is what misses the target
    AWorkDuration* (*wdCreate)();
    void (*wdRelease)(AWorkDuration*);
    void (*wdStart)(AWorkDuration*, int64_t);
    void (*wdTotal)(AWorkDuration*, int64_t);
    void (*wdCpu)(AWorkDuration*, int64_t);
    void (*wdGpu)(AWorkDuration*, int64_t);
    int (*report2)(APerformanceHintSession*, AWorkDuration*);
} g_api;

std::mutex g_mutex;
APerformanceHintSession* g_session = nullptr;
std::vector<int32_t> g_tids;
int64_t g_target_ns = 16666667;

}  // namespace

void PerfHintStart(int fps_target) {
    if (!SettingInt("perf_hint", 1)) return;
    void* lib = dlopen("libandroid.so", RTLD_NOW);
    if (!lib) return;
    g_api.getManager = reinterpret_cast<decltype(g_api.getManager)>(dlsym(lib, "APerformanceHint_getManager"));
    g_api.createSession = reinterpret_cast<decltype(g_api.createSession)>(dlsym(lib, "APerformanceHint_createSession"));
    g_api.updateTarget =
        reinterpret_cast<decltype(g_api.updateTarget)>(dlsym(lib, "APerformanceHint_updateTargetWorkDuration"));
    g_api.reportActual =
        reinterpret_cast<decltype(g_api.reportActual)>(dlsym(lib, "APerformanceHint_reportActualWorkDuration"));
    g_api.setThreads = reinterpret_cast<decltype(g_api.setThreads)>(dlsym(lib, "APerformanceHint_setThreads"));
    auto sym = [&](auto& f, const char* n) { f = reinterpret_cast<std::remove_reference_t<decltype(f)>>(dlsym(lib, n)); };
    sym(g_api.wdCreate, "AWorkDuration_create");
    sym(g_api.wdRelease, "AWorkDuration_release");
    sym(g_api.wdStart, "AWorkDuration_setWorkPeriodStartTimestampNanos");
    sym(g_api.wdTotal, "AWorkDuration_setActualTotalDurationNanos");
    sym(g_api.wdCpu, "AWorkDuration_setActualCpuDurationNanos");
    sym(g_api.wdGpu, "AWorkDuration_setActualGpuDurationNanos");
    sym(g_api.report2, "APerformanceHint_reportActualWorkDuration2");
    if (!g_api.getManager || !g_api.createSession || !g_api.updateTarget || !g_api.reportActual) return;
    APerformanceHintManager* manager = g_api.getManager();
    if (!manager) return;
    std::lock_guard<std::mutex> lock(g_mutex);
    g_target_ns = 1000000000ll / (fps_target > 0 ? fps_target : 60);
    g_tids.push_back(int32_t(gettid()));
    g_session = g_api.createSession(manager, g_tids.data(), g_tids.size(), g_target_ns);
    Log("perf hint: %s (target %.1f ms, %zu threads, GPU time %s)", g_session ? "session" : "unavailable",
        double(g_target_ns) / 1e6, g_tids.size(), g_api.report2 && g_api.wdGpu ? "reported" : "unsupported");
}

// A thread that works on every frame (the engine's render thread, the audio threads): part of the session
// (Android 14+).
// Threads may register before the session exists (the engine raises its render thread during EngineInitialize,
// before the main loop starts the session): they are kept and join it then.
void PerfHintAddThread(int tid) {
    std::lock_guard<std::mutex> lock(g_mutex);
    for (int32_t t : g_tids)
        if (t == tid) return;
    g_tids.push_back(int32_t(tid));
    if (g_session && g_api.setThreads) g_api.setThreads(g_session, g_tids.data(), g_tids.size());
}

void PerfHintFrame(int64_t start_ns, int64_t total_ns, int64_t cpu_ns, int64_t gpu_ns) {
    if (!g_session || total_ns <= 0 || cpu_ns <= 0) return;
    if (g_api.report2 && g_api.wdCreate && g_api.wdGpu && g_api.wdCpu && g_api.wdTotal && g_api.wdStart) {
        static AWorkDuration* wd = g_api.wdCreate();
        if (wd) {
            g_api.wdStart(wd, start_ns);
            g_api.wdTotal(wd, total_ns);
            g_api.wdCpu(wd, cpu_ns);
            g_api.wdGpu(wd, gpu_ns > 0 ? gpu_ns : 0);
            if (g_api.report2(g_session, wd) == 0) return;
        }
    }
    g_api.reportActual(g_session, cpu_ns);
}

}  // namespace native

#else

namespace native {

void PerfHintStart(int) {}
void PerfHintAddThread(int) {}
void PerfHintFrame(int64_t, int64_t, int64_t, int64_t) {}

}  // namespace native

#endif
