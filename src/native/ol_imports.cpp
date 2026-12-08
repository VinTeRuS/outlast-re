// Imports of OLGame.exe and its extra images that the rest of the host lacks. Real semantics: SLists, timer queues,
// the wide file/environment/format APIs, small helpers (GUIDs, BSTRs, argv). Everything the port does not need
// (console, IME, dbghelp, wininet, nvtt, D3DX/D3DCompiler shader compilation, Steam) fails cleanly.
#include <time.h>
#include <unistd.h>

#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>
#include <random>
#include <string>
#include <thread>
#include <vector>

#include "win.h"

namespace native {
void ProbeLog(const char* what, int v);  // game_imports.cpp
namespace {

template <int N, uint32_t V>
void Ret(Ctx* c) { Return(c, V, N); }

// Calls another import handler from inside one: pushes the arguments and a dummy return address, runs it, restores esp.
uint32_t Nested(Ctx* c, const char* dll, const char* name, std::initializer_list<uint32_t> args) {
    uint32_t esp0 = c->esp;
    for (auto it = args.end(); it != args.begin();) {
        c->esp -= 4;
        W32(c->esp, *--it);
    }
    c->esp -= 4;
    W32(c->esp, 0);
    DispatchImport(c, ImportThunk(dll, name));
    c->esp = esp0;
    return c->eax;
}
uint32_t K32(Ctx* c, const char* name, std::initializer_list<uint32_t> args) { return Nested(c, "kernel32.dll", name, args); }

// A UTF-8 copy of a guest wide string, as a guest ANSI string for the A handlers (freed by the caller).
uint32_t Narrow(uint32_t w) { return w ? GuestStrdup(WideToUtf8(w).c_str()) : 0; }

// ---- kernel32: SLists (8-byte header: next, depth, sequence). A mutex is lock-free-correct enough: only these
// functions touch the header. ----
std::mutex g_slist;
void k_InitializeSListHead(Ctx* c) {
    W32(Arg(c, 0), 0);
    W32(Arg(c, 0) + 4, 0);
    Return(c, 0, 1);
}
void k_InterlockedPushEntrySList(Ctx* c) {
    uint32_t head = Arg(c, 0), entry = Arg(c, 1);
    std::lock_guard<std::mutex> lock(g_slist);
    uint32_t first = R32(head);
    W32(entry, first);
    W32(head, entry);
    W32(head + 4, R32(head + 4) + 1 + 0x10000);  // depth (low 16 bits) and sequence
    Return(c, first, 2);
}
void k_InterlockedPopEntrySList(Ctx* c) {
    uint32_t head = Arg(c, 0);
    std::lock_guard<std::mutex> lock(g_slist);
    uint32_t first = R32(head);
    if (first) {
        W32(head, R32(first));
        W32(head + 4, R32(head + 4) - 1 + 0x10000);
    }
    Return(c, first, 1);
}
void k_InterlockedFlushSList(Ctx* c) {
    uint32_t head = Arg(c, 0);
    std::lock_guard<std::mutex> lock(g_slist);
    uint32_t first = R32(head);
    W32(head, 0);
    W32(head + 4, R32(head + 4) & 0xffff0000u);
    Return(c, first, 1);
}
void k_QueryDepthSList(Ctx* c) { Return(c, R32(Arg(c, 0) + 4) & 0xffff, 1); }

// ---- kernel32: timer queues. One host thread per timer; the callback runs as guest code on it. ----
struct Timer {
    std::mutex m;
    std::condition_variable cv;
    bool dead = false, running = false, finished = false;
    uint32_t queue = 0, done_event = 0;
};
std::mutex g_timers_mutex;
std::map<uint32_t, std::shared_ptr<Timer>> g_timers;
uint32_t g_next_timer = 0x7100;

void k_CreateTimerQueue(Ctx* c) { Return(c, 0x7001); }
void k_CreateTimerQueueTimer(Ctx* c) {  // (phNew, queue, callback, param, due ms, period ms, flags)
    uint32_t cb = Arg(c, 2), param = Arg(c, 3), due = Arg(c, 4), period = Arg(c, 5);
    auto t = std::make_shared<Timer>();
    t->queue = Arg(c, 1);
    uint32_t id;
    {
        std::lock_guard<std::mutex> lock(g_timers_mutex);
        id = g_next_timer += 4;
        g_timers[id] = t;
    }
    W32(Arg(c, 0), id);
    std::thread([t, cb, param, due, period]() {
        AttachThread(1u << 20);
        auto wait = [&](uint32_t ms) {
            std::unique_lock<std::mutex> lock(t->m);
            t->cv.wait_for(lock, std::chrono::milliseconds(ms), [&] { return t->dead; });
            return !t->dead;
        };
        for (bool first = true; wait(first ? due : period); first = false) {
            { std::lock_guard<std::mutex> lock(t->m); t->running = true; }
            GuestCall(cb, {param, 1});
            { std::lock_guard<std::mutex> lock(t->m); t->running = false; }
            t->cv.notify_all();
            if (!period) break;
        }
        std::lock_guard<std::mutex> lock(t->m);
        t->finished = true;
        if (t->done_event) SignalEventHandle(t->done_event);
        t->cv.notify_all();
    }).detach();
    Return(c, 1, 7);
}
// Stops a timer; completion: -1 waits for a running callback, an event handle is signaled when it is done.
bool StopTimer(uint32_t id, uint32_t completion) {
    std::shared_ptr<Timer> t;
    {
        std::lock_guard<std::mutex> lock(g_timers_mutex);
        auto it = g_timers.find(id);
        if (it == g_timers.end()) return false;
        t = it->second;
        g_timers.erase(it);
    }
    std::unique_lock<std::mutex> lock(t->m);
    t->dead = true;
    t->cv.notify_all();
    if (completion == kInvalidHandle) t->cv.wait(lock, [&] { return t->finished; });
    else if (completion) {
        if (t->finished) SignalEventHandle(completion);
        else t->done_event = completion;
    }
    return true;
}
void k_DeleteTimerQueueTimer(Ctx* c) {
    bool ok = StopTimer(Arg(c, 1), Arg(c, 2));
    if (!ok) SetLastError(87);
    Return(c, ok, 3);
}

void k_DeleteTimerQueueEx(Ctx* c) {  // (queue, completion): cancels the queue's timers, waiting for running callbacks
    std::vector<uint32_t> ids;
    {
        std::lock_guard<std::mutex> lock(g_timers_mutex);
        for (auto& [id, t] : g_timers)
            if (t->queue == Arg(c, 0)) ids.push_back(id);
    }
    for (uint32_t id : ids) StopTimer(id, kInvalidHandle);
    if (Arg(c, 1) && Arg(c, 1) != kInvalidHandle) SignalEventHandle(Arg(c, 1));
    Return(c, 1, 2);
}

// ---- kernel32: files, environment, strings ----
void k_FindFirstFileExW(Ctx* c) {  // (name, info level, data, search op, filter, flags) -> FindFirstFileW(name, data)
    uint32_t r = K32(c, "FindFirstFileW", {Arg(c, 0), Arg(c, 2)});
    Return(c, r, 6);
}
void k_GetFileSizeEx(Ctx* c) {
    uint32_t out = Arg(c, 1);
    auto* o = HandleObject(Arg(c, 0));
    if (!o || o->type != KType::File) {
        SetLastError(6);
        Return(c, 0, 2);
        return;
    }
    uint32_t lo = K32(c, "GetFileSize", {Arg(c, 0), out + 4});
    W32(out, lo);
    Return(c, 1, 2);
}
void k_MoveFileW(Ctx* c) {
    uint32_t a = Narrow(Arg(c, 0)), b = Narrow(Arg(c, 1));
    uint32_t r = K32(c, "MoveFileA", {a, b});
    HeapFree(a);
    HeapFree(b);
    Return(c, r, 2);
}
void k_SetCurrentDirectoryW(Ctx* c) {
    uint32_t a = Narrow(Arg(c, 0));
    uint32_t r = K32(c, "SetCurrentDirectoryA", {a});
    HeapFree(a);
    Return(c, r, 1);
}
void k_SetEnvironmentVariableW(Ctx* c) {
    uint32_t a = Narrow(Arg(c, 0)), b = Narrow(Arg(c, 1));
    uint32_t r = K32(c, "SetEnvironmentVariableA", {a, b});
    HeapFree(a);
    if (b) HeapFree(b);
    Return(c, r, 2);
}
void k_GetEnvironmentVariableW(Ctx* c) {
    uint32_t buf = Arg(c, 1), size = Arg(c, 2);
    uint32_t name = Narrow(Arg(c, 0)), tmp = HeapAlloc(8192);
    uint32_t n = K32(c, "GetEnvironmentVariableA", {name, tmp, 8192});
    HeapFree(name);
    if (n && n < 8192) {
        uint32_t w = PutWideString(buf, size, Str(tmp));  // fits: its length; else the size needed
        n = w;
    }
    HeapFree(tmp);
    Return(c, n, 3);
}
void k_FormatMessageW(Ctx* c) {  // no message tables: "Error <id>."
    uint32_t flags = Arg(c, 0), buf = Arg(c, 4), size = Arg(c, 5);
    std::string msg = "Error " + std::to_string(Arg(c, 2)) + ".";
    if (flags & 0x100) {  // ALLOCATE_BUFFER: the caller gets a pointer
        uint32_t p = HeapAlloc(uint32_t(msg.size() + 1) * 2);
        PutWideString(p, uint32_t(msg.size() + 1), msg);
        W32(buf, p);
        Return(c, uint32_t(msg.size()), 7);
        return;
    }
    uint32_t n = PutWideString(buf, size, msg);
    Return(c, n < size ? n : 0, 7);
}
void k_GetComputerNameW(Ctx* c) {
    uint32_t size = Arg(c, 1);
    uint32_t cap = R32(size);
    if (cap < 8) { W32(size, 8); SetLastError(111); Return(c, 0, 2); return; }
    W32(size, PutWideString(Arg(c, 0), cap, "OUTLAST"));
    Return(c, 1, 2);
}
void k_OutputDebugStringW(Ctx* c) {
    Log("debug: %s", WideToUtf8(Arg(c, 0)).c_str());
    Return(c, 0, 1);
}
void k_lstrlenA(Ctx* c) { Return(c, uint32_t(strlen(Str(Arg(c, 0)))), 1); }

// Date/time pictures ("ddd, MMM d yyyy", "HH:mm:ss tt"), as far as en-US formats need.
std::string Picture(const char* fmt, const uint16_t st[8], bool time) {
    static const char* months[] = {"January", "February", "March", "April", "May", "June", "July", "August",
                                   "September", "October", "November", "December"};
    static const char* days[] = {"Sunday", "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday"};
    char b[32];
    std::string out;
    for (const char* p = fmt; *p;) {
        if (*p == '\'') {
            for (++p; *p && *p != '\''; ++p) out += *p;
            if (*p) ++p;
            continue;
        }
        const char* q = p;
        while (*q == *p) ++q;
        int n = int(q - p);
        int h12 = st[4] % 12 ? st[4] % 12 : 12;
        switch (*p) {
            case 'd': if (n <= 2) { snprintf(b, sizeof b, n == 1 ? "%d" : "%02d", st[3]); out += b; }
                      else out += n == 3 ? std::string(days[st[2] % 7]).substr(0, 3) : days[st[2] % 7]; break;
            case 'M': if (n <= 2) { snprintf(b, sizeof b, n == 1 ? "%d" : "%02d", st[1]); out += b; }
                      else out += n == 3 ? std::string(months[(st[1] + 11) % 12]).substr(0, 3) : months[(st[1] + 11) % 12]; break;
            case 'y': snprintf(b, sizeof b, n <= 2 ? "%02d" : "%04d", n <= 2 ? st[0] % 100 : st[0]); out += b; break;
            case 'h': snprintf(b, sizeof b, n == 1 ? "%d" : "%02d", h12); out += b; break;
            case 'H': snprintf(b, sizeof b, n == 1 ? "%d" : "%02d", st[4]); out += b; break;
            case 'm': snprintf(b, sizeof b, n == 1 ? "%d" : "%02d", st[5]); out += b; break;
            case 's': snprintf(b, sizeof b, n == 1 ? "%d" : "%02d", st[6]); out += b; break;
            case 't': out += st[4] < 12 ? (n == 1 ? "A" : "AM") : (n == 1 ? "P" : "PM"); break;
            default: out.append(p, size_t(n)); break;
        }
        p = q;
    }
    (void)time;
    return out;
}
// (locale, flags, SYSTEMTIME*, format, buffer, size); 0 as size asks for the length.
void DateTime(Ctx* c, bool time) {
    uint16_t st[8];
    if (Arg(c, 2)) {
        for (int i = 0; i < 8; ++i) st[i] = uint16_t(R16(Arg(c, 2) + 2 * uint32_t(i)));
    } else {
        time_t t = ::time(nullptr);
        tm l;
        localtime_r(&t, &l);
        uint16_t v[8] = {uint16_t(l.tm_year + 1900), uint16_t(l.tm_mon + 1), uint16_t(l.tm_wday), uint16_t(l.tm_mday),
                         uint16_t(l.tm_hour), uint16_t(l.tm_min), uint16_t(l.tm_sec), 0};
        memcpy(st, v, sizeof st);
    }
    uint32_t flags = Arg(c, 1);
    std::string pic = Arg(c, 3) ? WideToUtf8(Arg(c, 3)) : "";
    if (pic.empty())
        pic = time ? ((flags & 8) ? ((flags & 2) ? "HH:mm" : "HH:mm:ss") : ((flags & 2) ? "h:mm tt" : "h:mm:ss tt"))
                   : ((flags & 2) ? "dddd, MMMM dd, yyyy" : "M/d/yyyy");
    std::string s = Picture(pic.c_str(), st, time);
    uint32_t need = uint32_t(s.size() + 1), cap = Arg(c, 5);
    if (!cap) { Return(c, need, 6); return; }
    if (cap < need) { SetLastError(122); Return(c, 0, 6); return; }
    PutWideString(Arg(c, 4), cap, s);
    Return(c, need, 6);
}
void k_GetDateFormatW(Ctx* c) { DateTime(c, false); }
void k_GetTimeFormatW(Ctx* c) { DateTime(c, true); }

void k_GetThreadTimes(Ctx* c) {  // (thread, creation, exit, kernel, user): CPU time of the calling thread
    timespec ts;
    clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts);
    auto put = [](uint32_t p, uint64_t v) { W32(p, uint32_t(v)); W32(p + 4, uint32_t(v >> 32)); };
    put(Arg(c, 1), (uint64_t(time(nullptr)) + 11644473600ull) * 10000000ull);
    put(Arg(c, 2), 0);
    put(Arg(c, 3), 0);
    put(Arg(c, 4), uint64_t(ts.tv_sec) * 10000000ull + uint64_t(ts.tv_nsec) / 100);
    Return(c, 1, 5);
}
void k_LocalFileTimeToFileTime(Ctx* c) {  // the host's zone is UTC to the game (GetTimeZoneInformation: bias 0)
    W32(Arg(c, 1), R32(Arg(c, 0)));
    W32(Arg(c, 1) + 4, R32(Arg(c, 0) + 4));
    Return(c, 1, 2);
}
void k_OpenEventW(Ctx* c) { SetLastError(2); Return(c, 0, 3); }  // events are never named across processes
void k_PulseEvent(Ctx* c) {
    uint32_t h = Arg(c, 0);
    uint32_t r = K32(c, "SetEvent", {h});
    usleep(1000);  // let the waiters see it
    K32(c, "ResetEvent", {h});
    Return(c, r, 1);
}
void k_SignalObjectAndWait(Ctx* c) {  // (signal, wait, ms, alertable)
    KObject* o = HandleObject(Arg(c, 0));
    if (o && o->type == KType::Event) K32(c, "SetEvent", {Arg(c, 0)});
    else if (o && o->type == KType::Semaphore) K32(c, "ReleaseSemaphore", {Arg(c, 0), 1, 0});
    else if (o && o->type == KType::Mutex) K32(c, "ReleaseMutex", {Arg(c, 0)});
    else { SetLastError(6); Return(c, 0xffffffffu, 4); return; }
    Return(c, K32(c, "WaitForSingleObject", {Arg(c, 1), Arg(c, 2)}), 4);
}
void k_CreateSemaphoreW(Ctx* c) { Return(c, K32(c, "CreateSemaphoreA", {Arg(c, 0), Arg(c, 1), Arg(c, 2), 0}), 4); }
void k_FreeLibraryAndExitThread(Ctx* c) { K32(c, "ExitThread", {Arg(c, 1)}); Return(c, 0, 2); }
void k_RtlCaptureContext(Ctx* c) {  // CONTEXT: only Eip/Esp/Ebp are filled in
    uint32_t ctx = Arg(c, 0);
    for (uint32_t i = 0; i < 0x2cc; i += 4) W32(ctx + i, 0);
    W32(ctx, 0x10007);  // CONTEXT_CONTROL | INTEGER
    W32(ctx + 0xb8, R32(c->esp));
    W32(ctx + 0xc4, c->esp + 4);
    W32(ctx + 0xb4, c->ebp);
    Return(c, 0, 1);
}
void k_GetProcessMemoryInfo(Ctx* c) {  // (process, PROCESS_MEMORY_COUNTERS*, cb)
    uint32_t p = Arg(c, 1);
    unsigned long total = 0, rss = 0;
    if (FILE* f = fopen("/proc/self/statm", "r")) {
        if (fscanf(f, "%lu %lu", &total, &rss) != 2) total = rss = 0;
        fclose(f);
    }
    uint32_t ws = uint32_t(rss * 4096), vm = uint32_t(total * 4096);
    for (uint32_t i = 4; i < 40; i += 4) W32(p + i, 0);
    W32(p, 40);
    W32(p + 8, ws);   // PeakWorkingSetSize
    W32(p + 12, ws);  // WorkingSetSize
    W32(p + 32, vm);  // PagefileUsage
    W32(p + 36, vm);
    Return(c, 1, 3);
}

// ---- ole32 / oleaut32 / shell32 ----
void o_CoCreateGuid(Ctx* c) {
    static std::mutex m;
    static std::mt19937_64 rng{std::random_device{}()};
    uint64_t a, b;
    {
        std::lock_guard<std::mutex> lock(m);
        a = rng();
        b = rng();
    }
    a = (a & ~0xf000ull) | 0x4000ull;                 // version 4 (Data3)
    b = (b & 0x3fffffffffffffffull) | 0x8000000000000000ull;  // variant
    uint32_t g = Arg(c, 0);
    W32(g, uint32_t(a >> 32)); W32(g + 4, uint32_t(a)); W32(g + 8, uint32_t(b >> 32)); W32(g + 12, uint32_t(b));
    Return(c, 0, 1);
}
void o_CoTaskMemAlloc(Ctx* c) { Return(c, HeapAlloc(Arg(c, 0) ? Arg(c, 0) : 1), 1); }
void o_SysAllocStringByteLen(Ctx* c) {  // BSTR: byte length before the data, NUL after it
    uint32_t src = Arg(c, 0), n = Arg(c, 1);
    uint32_t block = HeapAlloc(4 + n + 4);
    W32(block, n);
    for (uint32_t i = 0; i < n; ++i) W8(block + 4 + i, src ? R8(src + i) : 0);
    W32(block + 4 + n, 0);
    Return(c, block + 4, 2);
}
void o_SysStringLen(Ctx* c) { Return(c, Arg(c, 0) ? R32(Arg(c, 0) - 4) / 2 : 0, 1); }
void sh_CommandLineToArgvW(Ctx* c) {  // Windows quoting rules: 2n backslashes before a quote give n, an odd one escapes it
    uint32_t line = Arg(c, 0);
    std::vector<std::string> args;
    std::string cur;
    bool in_arg = false, quoted = false;
    for (uint32_t i = 0;; ++i) {
        uint32_t ch = R16(line + 2 * i);
        if (!ch || (!quoted && (ch == ' ' || ch == '\t'))) {
            if (in_arg) args.push_back(cur);
            cur.clear();
            in_arg = false;
            if (!ch) break;
            continue;
        }
        in_arg = true;
        if (ch == '\\') {
            uint32_t j = i;
            while (R16(line + 2 * j) == '\\') ++j;
            uint32_t n = j - i;
            if (R16(line + 2 * j) == '"') {
                cur.append(n / 2, '\\');
                if (n & 1) cur += '"'; else quoted = !quoted;
                i = j;
            } else {
                cur.append(n, '\\');
                i = j - 1;
            }
        } else if (ch == '"') {
            quoted = !quoted;
        } else {
            cur += ch < 0x80 ? char(ch) : '?';
        }
    }
    uint32_t bytes = 4 * uint32_t(args.size() + 1);
    for (auto& a : args) bytes += 2 * uint32_t(a.size() + 1);
    uint32_t block = HeapAlloc(bytes), p = block + 4 * uint32_t(args.size() + 1);
    for (size_t i = 0; i < args.size(); ++i) {
        W32(block + 4 * uint32_t(i), p);
        PutWideString(p, uint32_t(args[i].size() + 1), args[i]);
        p += 2 * uint32_t(args[i].size() + 1);
    }
    W32(block + 4 * uint32_t(args.size()), 0);
    if (Arg(c, 1)) W32(Arg(c, 1), uint32_t(args.size()));
    Return(c, block, 2);
}

// ---- d3dx9_43 ----
void d_D3DXMatrixInverse(Ctx* c) {  // (out, float* determinant, in): Laplace expansion by 2x2 minors, row-major
    // UE3 calls this thousands of times a frame on the render thread: 12 2x2 determinants and one division.
    float m[16];
    memcpy(m, Ptr<float>(Arg(c, 2)), sizeof m);
    const float s0 = m[0] * m[5] - m[1] * m[4], s1 = m[0] * m[6] - m[2] * m[4], s2 = m[0] * m[7] - m[3] * m[4];
    const float s3 = m[1] * m[6] - m[2] * m[5], s4 = m[1] * m[7] - m[3] * m[5], s5 = m[2] * m[7] - m[3] * m[6];
    const float c5 = m[10] * m[15] - m[11] * m[14], c4 = m[9] * m[15] - m[11] * m[13], c3 = m[9] * m[14] - m[10] * m[13];
    const float c2 = m[8] * m[15] - m[11] * m[12], c1 = m[8] * m[14] - m[10] * m[12], c0 = m[8] * m[13] - m[9] * m[12];
    const float det = s0 * c5 - s1 * c4 + s2 * c3 + s3 * c2 - s4 * c1 + s5 * c0;
    if (Arg(c, 1)) WF32(Arg(c, 1), det);
    if (det == 0.f) { Return(c, 0, 3); return; }
    const float k = 1.f / det;
    const float r[16] = {
        (m[5] * c5 - m[6] * c4 + m[7] * c3) * k,  (-m[1] * c5 + m[2] * c4 - m[3] * c3) * k,
        (m[13] * s5 - m[14] * s4 + m[15] * s3) * k, (-m[9] * s5 + m[10] * s4 - m[11] * s3) * k,
        (-m[4] * c5 + m[6] * c2 - m[7] * c1) * k, (m[0] * c5 - m[2] * c2 + m[3] * c1) * k,
        (-m[12] * s5 + m[14] * s2 - m[15] * s1) * k, (m[8] * s5 - m[10] * s2 + m[11] * s1) * k,
        (m[4] * c4 - m[5] * c2 + m[7] * c0) * k,  (-m[0] * c4 + m[1] * c2 - m[3] * c0) * k,
        (m[12] * s4 - m[13] * s2 + m[15] * s0) * k, (-m[8] * s4 + m[9] * s2 - m[11] * s0) * k,
        (-m[4] * c3 + m[5] * c1 - m[6] * c0) * k, (m[0] * c3 - m[1] * c1 + m[2] * c0) * k,
        (-m[12] * s3 + m[13] * s1 - m[14] * s0) * k, (m[8] * s3 - m[9] * s1 + m[10] * s0) * k};
    memcpy(Ptr<float>(Arg(c, 0)), r, sizeof r);
    Return(c, Arg(c, 0), 3);
}

// ---- user32 (wide variants forward to the A handlers) ----
void u_GetMessageW(Ctx* c) {  // PeekMessage with a short sleep; 0 on WM_QUIT
    for (;;) {
        if (Nested(c, "user32.dll", "PeekMessageW", {Arg(c, 0), Arg(c, 1), Arg(c, 2), Arg(c, 3), 1})) break;
        usleep(1000);
    }
    Return(c, R32(Arg(c, 0) + 4) != 0x12, 4);
}
void u_Fwd2A(Ctx* c, const char* name, int n) {  // same arguments, A handler
    uint32_t a[6] = {};
    for (int i = 0; i < n; ++i) a[i] = Arg(c, i);
    uint32_t r = n == 2 ? Nested(c, "user32.dll", name, {a[0], a[1]})
               : n == 3 ? Nested(c, "user32.dll", name, {a[0], a[1], a[2]})
                        : Nested(c, "user32.dll", name, {a[0], a[1], a[2], a[3]});
    Return(c, r, n);
}
void u_PostMessageW(Ctx* c) { u_Fwd2A(c, "PostMessageA", 4); }
void u_GetMonitorInfoW(Ctx* c) { u_Fwd2A(c, "GetMonitorInfoA", 2); }
void u_SystemParametersInfoW(Ctx* c) { u_Fwd2A(c, "SystemParametersInfoA", 4); }
void u_SetWindowsHookExW(Ctx* c) { u_Fwd2A(c, "SetWindowsHookExA", 4); }
void u_LoadCursorW(Ctx* c) { Return(c, 0x00090000u | (Arg(c, 1) & 0xffff), 2); }
void u_LoadIconW(Ctx* c) { Return(c, 0x000a0000u | (Arg(c, 1) & 0xffff), 2); }
void u_CallWindowProcW(Ctx* c) {  // the class procedure is the game's own: call it
    Return(c, GuestCall(Arg(c, 0), {Arg(c, 1), Arg(c, 2), Arg(c, 3), Arg(c, 4)}), 5);
}
void u_RegisterClassW(Ctx* c) {  // WNDCLASSW -> WNDCLASSEXW
    uint32_t w = Arg(c, 0), ex = HeapAlloc(48);
    W32(ex, 48);
    for (uint32_t i = 0; i < 40; i += 4) W32(ex + 4 + i, R32(w + i));
    W32(ex + 44, 0);
    uint32_t r = Nested(c, "user32.dll", "RegisterClassExW", {ex});
    HeapFree(ex);
    Return(c, r, 1);
}
void u_UnregisterClassW(Ctx* c) { Return(c, 1, 2); }
void u_MapVirtualKeyW(Ctx* c) { Return(c, Nested(c, "user32.dll", "MapVirtualKeyExA", {Arg(c, 0), Arg(c, 1), 0}), 2); }
void u_GetKeyboardLayoutNameW(Ctx* c) { PutWideString(Arg(c, 0), 9, "00000409"); Return(c, 1, 1); }
void u_GetKeyboardLayoutNameA(Ctx* c) { strcpy(Str(Arg(c, 0)), "00000409"); Return(c, 1, 1); }
void u_GetKeyboardLayoutList(Ctx* c) {
    if (Arg(c, 0) && Arg(c, 1)) W32(Arg(c, 1), 0x04090409u);
    Return(c, 1, 2);
}
void u_GetCursorInfo(Ctx* c) {  // (cbSize, flags, hCursor, pt)
    uint32_t p = Arg(c, 0);
    W32(p + 4, 1);
    W32(p + 8, 0);
    Nested(c, "user32.dll", "GetCursorPos", {p + 12});
    Return(c, 1, 1);
}
void u_ClipCursor(Ctx* c) {  // (RECT* or NULL)
    ProbeLog("ClipCursor", Arg(c, 0) != 0);
    Return(c, 1, 1);
}
void u_GetClipCursor(Ctx* c) {
    uint32_t r = Arg(c, 0);
    W32(r, 0);
    W32(r + 4, 0);
    W32(r + 8, Nested(c, "user32.dll", "GetSystemMetrics", {0}));
    W32(r + 12, Nested(c, "user32.dll", "GetSystemMetrics", {1}));
    Return(c, 1, 1);
}
void u_SetRectEmpty(Ctx* c) {
    for (uint32_t i = 0; i < 16; i += 4) W32(Arg(c, 0) + i, 0);
    Return(c, 1, 1);
}
void u_EnumDisplaySettingsW(Ctx* c) {  // DEVMODEW = DEVMODEA with a 32-unit wide device name: shift the rest by 32 bytes
    uint32_t dm = Arg(c, 2), a = HeapAlloc(156);
    uint32_t r = Nested(c, "user32.dll", "EnumDisplaySettingsA", {0, Arg(c, 1), a});
    if (r) {
        for (uint32_t i = 0; i < 64; i += 4) W32(dm + i, 0);
        for (uint32_t i = 32; i < 156; i += 4) W32(dm + 32 + i, R32(a + i));
        W16(dm + 68, 220);
    }
    HeapFree(a);
    Return(c, r, 3);
}

// ---- wsock32 / ws2_32 by name (the game never goes online) ----
void ws_ntohs(Ctx* c) { uint32_t v = Arg(c, 0) & 0xffff; Return(c, (v >> 8) | (v & 0xff) << 8, 1); }
void ws_ntohl(Ctx* c) { Return(c, __builtin_bswap32(Arg(c, 0)), 1); }
void ws_gethostname(Ctx* c) { strncpy(Str(Arg(c, 0)), "outlast", Arg(c, 1)); Return(c, 0, 2); }

// ---- steam_api: the game runs as if Steam were not installed ----
void s_Zero(Ctx* c) { Return(c, 0); }

// ---- nvtt (thiscall; constructors return this) ----
void nv_Ctor(Ctx* c) { Return(c, c->ecx); }

#define K(name) {"kernel32.dll", #name, k_##name}
template <int N> void NvFalse(Ctx* c) { Return(c, 0, N); }

const ImportDef kDefs[] = {
    K(InitializeSListHead), K(InterlockedPushEntrySList), K(InterlockedPopEntrySList), K(InterlockedFlushSList),
    K(QueryDepthSList), K(CreateTimerQueue), K(CreateTimerQueueTimer), K(DeleteTimerQueueTimer), K(DeleteTimerQueueEx),
    K(FindFirstFileExW), K(GetFileSizeEx), K(MoveFileW), K(SetCurrentDirectoryW), K(SetEnvironmentVariableW),
    K(GetEnvironmentVariableW), K(FormatMessageW), K(GetComputerNameW), K(OutputDebugStringW), K(lstrlenA),
    K(GetDateFormatW), K(GetTimeFormatW), K(GetThreadTimes), K(LocalFileTimeToFileTime), K(OpenEventW), K(PulseEvent),
    K(SignalObjectAndWait), K(CreateSemaphoreW), K(FreeLibraryAndExitThread), K(RtlCaptureContext),
    {"kernel32.dll", "RtlCaptureStackBackTrace", Ret<4, 0>},
    {"kernel32.dll", "GetProcessId", Ret<1, 0x1000>},
    {"kernel32.dll", "DisableThreadLibraryCalls", Ret<1, 1>},
    {"kernel32.dll", "DebugBreak", Ret<0, 0>},
    {"kernel32.dll", "HeapCompact", Ret<2, 0>},
    {"kernel32.dll", "HeapQueryInformation", Ret<5, 0>},
    {"kernel32.dll", "HeapSetInformation", Ret<4, 1>},
    {"kernel32.dll", "LockFile", Ret<5, 1>},  // one process: nothing else can hold a lock
    {"kernel32.dll", "UnlockFile", Ret<5, 1>},
    {"kernel32.dll", "SetCriticalSectionSpinCount", Ret<2, 0>},
    {"kernel32.dll", "SetDllDirectoryW", Ret<1, 1>},
    {"kernel32.dll", "SetLocalTime", Ret<1, 0>},
    {"kernel32.dll", "AllocConsole", Ret<0, 0>}, {"kernel32.dll", "FreeConsole", Ret<0, 1>},
    {"kernel32.dll", "Beep", Ret<2, 1>},
    {"kernel32.dll", "GetConsoleScreenBufferInfo", Ret<2, 0>},
    {"kernel32.dll", "GetNumberOfConsoleInputEvents", Ret<2, 0>},
    {"kernel32.dll", "PeekConsoleInputA", Ret<4, 0>}, {"kernel32.dll", "ReadConsoleInputA", Ret<4, 0>},
    {"kernel32.dll", "ReadConsoleInputW", Ret<4, 0>}, {"kernel32.dll", "ReadConsoleW", Ret<5, 0>},
    {"kernel32.dll", "SetConsoleMode", Ret<2, 0>}, {"kernel32.dll", "SetConsoleScreenBufferSize", Ret<2, 0>},
    {"kernel32.dll", "SetConsoleTextAttribute", Ret<2, 0>}, {"kernel32.dll", "SetConsoleTitleW", Ret<1, 0>},
    {"psapi.dll", "GetProcessMemoryInfo", k_GetProcessMemoryInfo},
    {"psapi.dll", "GetPerformanceInfo", Ret<3, 0>},
    {"ole32.dll", "CoCreateGuid", o_CoCreateGuid}, {"ole32.dll", "CoTaskMemAlloc", o_CoTaskMemAlloc},
    {"ole32.dll", "CoFreeUnusedLibraries", Ret<0, 0>},
    {"oleaut32.dll", "SysAllocStringByteLen", o_SysAllocStringByteLen}, {"oleaut32.dll", "SysStringLen", o_SysStringLen},
    {"oleaut32.dll", "#7", o_SysStringLen}, {"oleaut32.dll", "#150", o_SysAllocStringByteLen},  // by ordinal
    {"shell32.dll", "CommandLineToArgvW", sh_CommandLineToArgvW},
    {"advapi32.dll", "RegEnumKeyExA", Ret<8, 259>},     // ERROR_NO_MORE_ITEMS
    {"advapi32.dll", "RegQueryInfoKeyW", Ret<12, 6>},   // ERROR_INVALID_HANDLE
    {"iphlpapi.dll", "GetAdaptersInfo", Ret<2, 232>},    // ERROR_NO_DATA
    {"d3d9.dll", "D3DPERF_BeginEvent", Ret<2, 0>}, {"d3d9.dll", "D3DPERF_EndEvent", Ret<0, 0>},
    {"d3d9.dll", "D3DPERF_SetOptions", Ret<1, 0>},
    // no shader compiler: the game ships SM3 shader caches; E_FAIL makes it fall back
    {"d3dcompiler_43.dll", "D3DCompile", Ret<11, 0x80004005u>}, {"d3dcompiler_43.dll", "D3DPreprocess", Ret<7, 0x80004005u>},
    {"d3dcompiler_43.dll", "D3DReflect", Ret<4, 0x80004005u>},
    {"d3dx11_43.dll", "D3DX11CheckVersion", Ret<1, 0>},
    {"d3dx9_43.dll", "D3DXCheckVersion", Ret<2, 1>}, {"d3dx9_43.dll", "D3DXCompileShader", Ret<10, 0x80004005u>},
    {"d3dx9_43.dll", "D3DXDebugMute", Ret<1, 0>}, {"d3dx9_43.dll", "D3DXDisassembleShader", Ret<4, 0x80004005u>},
    {"d3dx9_43.dll", "D3DXMatrixInverse", d_D3DXMatrixInverse},
    {"d3dx9_43.dll", "D3DXPreprocessShader", Ret<6, 0x80004005u>},
    {"dbghelp.dll", "MiniDumpWriteDump", Ret<7, 0>}, {"dbghelp.dll", "StackWalk64", Ret<9, 0>},
    {"dbghelp.dll", "SymFunctionTableAccess64", Ret<2, 0>}, {"dbghelp.dll", "SymGetModuleBase64", Ret<2, 0>},
    {"dbghelp.dll", "SymGetModuleInfo64", Ret<4, 0>}, {"dbghelp.dll", "SymGetOptions", Ret<0, 0>},
    {"dbghelp.dll", "SymSetSearchPath", Ret<2, 0>}, {"faultrep.dll", "ReportFault", Ret<2, 0>},
    {"gdi32.dll", "ChoosePixelFormat", Ret<2, 0>}, {"gdi32.dll", "CreateCompatibleBitmap", Ret<3, 0>},
    {"gdi32.dll", "CreateFontIndirectW", Ret<1, 0>}, {"gdi32.dll", "GetDIBits", Ret<7, 0>},
    {"gdi32.dll", "GetObjectW", Ret<3, 0>}, {"gdi32.dll", "GetTextExtentPoint32W", Ret<4, 0>},
    {"gdi32.dll", "SetPixelFormat", Ret<3, 0>}, {"gdi32.dll", "SwapBuffers", Ret<1, 0>},
    {"gdi32.dll", "TextOutW", Ret<5, 0>},
    {"imm32.dll", "ImmAssociateContext", Ret<2, 0>}, {"imm32.dll", "ImmAssociateContextEx", Ret<3, 0>},
    {"imm32.dll", "ImmCreateContext", Ret<0, 0>}, {"imm32.dll", "ImmDestroyContext", Ret<1, 0>},
    {"imm32.dll", "ImmGetDefaultIMEWnd", Ret<1, 0>}, {"imm32.dll", "ImmGetIMEFileNameA", Ret<3, 0>},
    {"imm32.dll", "ImmGetProperty", Ret<2, 0>}, {"imm32.dll", "ImmGetVirtualKey", Ret<1, 0>},
    {"imm32.dll", "ImmIsUIMessageW", Ret<4, 0>}, {"imm32.dll", "ImmSetCandidateWindow", Ret<2, 0>},
    {"imm32.dll", "ImmSetCompositionWindow", Ret<2, 0>},
    {"user32.dll", "GetMessageW", u_GetMessageW}, {"user32.dll", "PostMessageW", u_PostMessageW},
    {"user32.dll", "PostThreadMessageW", Ret<4, 0>}, {"user32.dll", "GetMonitorInfoW", u_GetMonitorInfoW},
    {"user32.dll", "SystemParametersInfoW", u_SystemParametersInfoW},
    {"user32.dll", "SetWindowsHookExW", u_SetWindowsHookExW}, {"user32.dll", "LoadCursorW", u_LoadCursorW},
    {"user32.dll", "LoadIconW", u_LoadIconW}, {"user32.dll", "CallWindowProcW", u_CallWindowProcW},
    {"user32.dll", "RegisterClassW", u_RegisterClassW}, {"user32.dll", "UnregisterClassW", u_UnregisterClassW},
    {"user32.dll", "MapVirtualKeyW", u_MapVirtualKeyW},
    {"user32.dll", "GetKeyboardLayoutNameW", u_GetKeyboardLayoutNameW},
    {"user32.dll", "GetKeyboardLayoutNameA", u_GetKeyboardLayoutNameA},
    {"user32.dll", "GetKeyboardLayoutList", u_GetKeyboardLayoutList},
    {"user32.dll", "ActivateKeyboardLayout", Ret<2, 0x04090409>},
    {"user32.dll", "GetCursorInfo", u_GetCursorInfo}, {"user32.dll", "GetClipCursor", u_GetClipCursor},
    {"user32.dll", "SetRectEmpty", u_SetRectEmpty}, {"user32.dll", "EnumDisplaySettingsW", u_EnumDisplaySettingsW},
    {"user32.dll", "ChangeDisplaySettingsW", Ret<2, 0>},  // DISP_CHANGE_SUCCESSFUL
    {"user32.dll", "ClipCursor", u_ClipCursor}, {"user32.dll", "DialogBoxParamW", Ret<5, 0>},
    {"user32.dll", "DrawStateW", Ret<10, 0>}, {"user32.dll", "GetCapture", Ret<0, 0>},
    {"user32.dll", "GetTopWindow", Ret<1, 0>}, {"user32.dll", "GetWindowInfo", Ret<2, 0>},
    {"user32.dll", "MapWindowPoints", Ret<4, 0>}, {"user32.dll", "RegisterDeviceNotificationW", Ret<3, 0x000b0000>},
    {"user32.dll", "RegisterHotKey", Ret<4, 1>}, {"user32.dll", "SetDlgItemTextW", Ret<3, 1>},
    {"user32.dll", "SetForegroundWindow", Ret<1, 1>}, {"user32.dll", "SetWindowPlacement", Ret<2, 1>},
    {"user32.dll", "ShowOwnedPopups", Ret<2, 1>}, {"user32.dll", "ToUnicodeEx", Ret<7, 0>},
    {"user32.dll", "UnregisterDeviceNotification", Ret<1, 1>}, {"user32.dll", "UnregisterHotKey", Ret<2, 1>},
    {"wininet.dll", "InternetOpenW", Ret<5, 0>}, {"wininet.dll", "InternetConnectW", Ret<8, 0>},
    {"wininet.dll", "HttpOpenRequestW", Ret<8, 0>}, {"wininet.dll", "HttpQueryInfoW", Ret<5, 0>},
    {"wininet.dll", "HttpSendRequestW", Ret<5, 0>}, {"wininet.dll", "InternetAttemptConnect", Ret<1, 12029>},
    {"wininet.dll", "InternetCheckConnectionW", Ret<3, 0>}, {"wininet.dll", "InternetCloseHandle", Ret<1, 1>},
    {"wininet.dll", "InternetCrackUrlW", Ret<4, 0>}, {"wininet.dll", "InternetGetConnectedState", Ret<2, 0>},
    {"wininet.dll", "InternetGetLastResponseInfoW", Ret<3, 0>}, {"wininet.dll", "InternetReadFile", Ret<4, 0>},
    {"wininet.dll", "InternetSetOptionW", Ret<4, 0>}, {"wininet.dll", "InternetSetStatusCallbackW", Ret<2, 0xffffffffu>},
    {"ws2_32.dll", "WSASendDisconnect", Ret<2, 0xffffffffu>}, {"ws2_32.dll", "gethostbyaddr", Ret<3, 0>},
    {"ws2_32.dll", "getnameinfo", Ret<7, 11001>},
    {"wsock32.dll", "WSACleanup", Ret<0, 0>}, {"wsock32.dll", "accept", Ret<3, 0xffffffffu>},
    {"wsock32.dll", "bind", Ret<3, 0xffffffffu>}, {"wsock32.dll", "gethostname", ws_gethostname},
    {"wsock32.dll", "getsockname", Ret<3, 0xffffffffu>}, {"wsock32.dll", "getsockopt", Ret<5, 0xffffffffu>},
    {"wsock32.dll", "htonl", ws_ntohl}, {"wsock32.dll", "ntohl", ws_ntohl}, {"wsock32.dll", "ntohs", ws_ntohs},
    {"wsock32.dll", "listen", Ret<2, 0xffffffffu>}, {"wsock32.dll", "recvfrom", Ret<6, 0xffffffffu>},
    {"wsock32.dll", "select", Ret<5, 0xffffffffu>}, {"wsock32.dll", "sendto", Ret<6, 0xffffffffu>},
    {"wsock32.dll", "setsockopt", Ret<5, 0xffffffffu>},
    // Steam: no client. The interface getters return NULL (the game checks them; see the Steam notes in plan.md).
    // steam_api exports are cdecl: the caller pops the arguments (Ret<0, ...>)
    {"steam_api.dll", "SteamAPI_RegisterCallback", Ret<0, 0>}, {"steam_api.dll", "SteamAPI_UnregisterCallback", Ret<0, 0>},
    {"steam_api.dll", "SteamAPI_RunCallbacks", Ret<0, 0>}, {"steam_api.dll", "SteamAPI_RestartAppIfNecessary", Ret<0, 0>},
    {"steam_api.dll", "SteamFriends", s_Zero}, {"steam_api.dll", "SteamGameServer", s_Zero},
    {"steam_api.dll", "SteamGameServerNetworking", s_Zero}, {"steam_api.dll", "SteamGameServerStats", s_Zero},
    {"steam_api.dll", "SteamGameServerUtils", s_Zero}, {"steam_api.dll", "SteamGameServer_BSecure", s_Zero},
    {"steam_api.dll", "SteamGameServer_GetSteamID", s_Zero}, {"steam_api.dll", "SteamGameServer_Init", s_Zero},
    {"steam_api.dll", "SteamGameServer_RunCallbacks", s_Zero}, {"steam_api.dll", "SteamGameServer_Shutdown", s_Zero},
    {"steam_api.dll", "SteamMatchmaking", s_Zero}, {"steam_api.dll", "SteamMatchmakingServers", s_Zero},
    {"steam_api.dll", "SteamNetworking", s_Zero}, {"steam_api.dll", "SteamRemoteStorage", s_Zero},
    {"steam_api.dll", "SteamUser", s_Zero}, {"steam_api.dll", "SteamUserStats", s_Zero},
    {"steam_api.dll", "SteamUtils", s_Zero},
    // nvtt: texture compression of the editor; nothing is compressed at run time
    {"nvtt.dll", "??0CompressionOptions@nvtt@@QAE@XZ", nv_Ctor}, {"nvtt.dll", "??0Compressor@nvtt@@QAE@XZ", nv_Ctor},
    {"nvtt.dll", "??0InputOptions@nvtt@@QAE@XZ", nv_Ctor}, {"nvtt.dll", "??0OutputOptions@nvtt@@QAE@XZ", nv_Ctor},
    {"nvtt.dll", "??1CompressionOptions@nvtt@@QAE@XZ", NvFalse<0>}, {"nvtt.dll", "??1Compressor@nvtt@@QAE@XZ", NvFalse<0>},
    {"nvtt.dll", "??1InputOptions@nvtt@@QAE@XZ", NvFalse<0>}, {"nvtt.dll", "??1OutputOptions@nvtt@@QAE@XZ", NvFalse<0>},
    {"nvtt.dll", "?enableCudaAcceleration@Compressor@nvtt@@QAEX_N@Z", NvFalse<1>},
    {"nvtt.dll", "?errorString@nvtt@@YAPBDW4Error@1@@Z", NvFalse<0>},  // cdecl; NULL string
    {"nvtt.dll", "?estimateSize@Compressor@nvtt@@QBEHABUInputOptions@2@ABUCompressionOptions@2@@Z", NvFalse<2>},
    {"nvtt.dll", "?process@Compressor@nvtt@@QBE_NABUInputOptions@2@ABUCompressionOptions@2@ABUOutputOptions@2@@Z", NvFalse<3>},
    {"nvtt.dll", "?setColorWeights@CompressionOptions@nvtt@@QAEXMMMM@Z", NvFalse<4>},
    {"nvtt.dll", "?setErrorHandler@OutputOptions@nvtt@@QAEXPAUErrorHandler@2@@Z", NvFalse<1>},
    {"nvtt.dll", "?setFormat@CompressionOptions@nvtt@@QAEXW4Format@2@@Z", NvFalse<1>},
    {"nvtt.dll", "?setFormat@InputOptions@nvtt@@QAEXW4InputFormat@2@@Z", NvFalse<1>},
    {"nvtt.dll", "?setGamma@InputOptions@nvtt@@QAEXMM@Z", NvFalse<2>},
    {"nvtt.dll", "?setMipmapData@InputOptions@nvtt@@QAE_NPBXHHHHH@Z", NvFalse<6>},
    {"nvtt.dll", "?setMipmapGeneration@InputOptions@nvtt@@QAEX_NH@Z", NvFalse<2>},
    {"nvtt.dll", "?setNormalMap@InputOptions@nvtt@@QAEX_N@Z", NvFalse<1>},
    {"nvtt.dll", "?setOutputHandler@OutputOptions@nvtt@@QAEXPAUOutputHandler@2@@Z", NvFalse<1>},
    {"nvtt.dll", "?setOutputHeader@OutputOptions@nvtt@@QAEX_N@Z", NvFalse<1>},
    {"nvtt.dll", "?setQuality@CompressionOptions@nvtt@@QAEXW4Quality@2@@Z", NvFalse<1>},
    {"nvtt.dll", "?setTextureLayout@InputOptions@nvtt@@QAEXW4TextureType@2@HHH@Z", NvFalse<4>},
    {"nvtt.dll", "?setWrapMode@InputOptions@nvtt@@QAEXW4WrapMode@2@@Z", NvFalse<1>},
};
const ImportRegistrar kReg(kDefs);

}  // namespace
}  // namespace native
