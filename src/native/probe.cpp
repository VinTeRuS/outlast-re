// Always-on hitch probe: every guest thread publishes the import it is inside (WinAPI or D3D9 method; 0 = guest
// code), a watcher thread samples all of them every 4 ms, and a long frame is logged with where each busy thread
// was during it ("probe: ..."). Two relaxed stores per import call; no setting needed to see the cause of a hitch.
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>
#include <unistd.h>
#include <sys/syscall.h>

#include "guest.h"

namespace native {

void Log(const char* fmt, ...);
const char* ImportSlotName(uint32_t slot);  // imports.cpp


namespace {
constexpr int kMaxThreads = 256;
ProbeMark g_marks[kMaxThreads];
std::atomic<int> g_count{0};
std::mutex g_mu;
// samples per slot since the last frame; never destroyed: the detached watcher outlives an exit() from another thread
auto* const g_hist = new std::unordered_map<uint32_t, uint32_t>[kMaxThreads];
uint32_t g_samples;

void Watch() {
    for (;;) {
        std::this_thread::sleep_for(std::chrono::milliseconds(4));
        std::lock_guard<std::mutex> l(g_mu);
        const int n = g_count.load(std::memory_order_acquire);
        for (int i = 0; i < n; ++i) ++g_hist[i][g_marks[i].cur.load(std::memory_order_relaxed)];
        ++g_samples;
    }
}

std::string ThreadName(int tid) {
    char p[64], b[32] = {};
    snprintf(p, sizeof p, "/proc/self/task/%d/comm", tid);
    if (FILE* f = fopen(p, "r")) {
        if (fgets(b, sizeof b, f)) b[strcspn(b, "\n")] = 0;
        fclose(f);
    }
    return b;
}
}  // namespace

ProbeMark* ProbeSelf() {
    thread_local ProbeMark* me = nullptr;
    if (__builtin_expect(me != nullptr, 1)) return me;
    static std::once_flag once;
    std::call_once(once, [] { std::thread(Watch).detach(); });
    const int i = g_count.load();
    if (i >= kMaxThreads) {
        static ProbeMark spare;
        return me = &spare;
    }
    g_marks[i].tid = int(syscall(SYS_gettid));
    g_count.store(i + 1, std::memory_order_release);  // shortcut: racy if two threads register at once; marks only
    return me = &g_marks[i];
}

// Called once a frame by the render thread: on a long frame, logs where the busy threads were; always starts a new
// window.
void ProbeFrame(double frame_ms, unsigned long long frame) {
    std::lock_guard<std::mutex> l(g_mu);
    if (frame_ms >= 50 && g_samples >= 4) {
        std::string line;
        const int n = g_count.load();
        for (int i = 0; i < n; ++i) {
            auto& h = g_hist[i];
            uint32_t total = 0, guest = 0;
            for (auto& kv : h) total += kv.second;
            auto it = h.find(0);
            if (it != h.end()) guest = it->second;
            // threads that sat in one wait the whole frame are idle workers; keep the ones that did something
            std::vector<std::pair<uint32_t, uint32_t>> top(h.begin(), h.end());
            if (total == 0 || (top.size() == 1 && top[0].first != 0)) continue;
            std::sort(top.begin(), top.end(), [](auto& a, auto& b) { return a.second > b.second; });
            line += " | " + ThreadName(g_marks[i].tid) + "/" + std::to_string(g_marks[i].tid) + ":";
            for (size_t k = 0; k < top.size() && k < 3; ++k) {
                char b[96];
                snprintf(b, sizeof b, " %s %u%%", top[k].first ? ImportSlotName(top[k].first - 1) : "guest",
                         top[k].second * 100 / total);
                line += b;
            }
            (void)guest;
        }
        Log("probe: frame %llu %.0f ms, where threads were (4 ms samples)%s", frame, frame_ms, line.c_str());
    }
    for (int i = 0, n = g_count.load(); i < n; ++i) g_hist[i].clear();
    g_samples = 0;
}

}  // namespace native
