#include <algorithm>
// Host services for the recompiled code (runtime.h) in the native host: dispatch of computed calls, imports,
// setjmp/longjmp, cpuid, traps.
#include <csetjmp>
#include <unordered_map>
#include <cstdlib>
#include <cstring>
#include <map>
#include <vector>
#include <mutex>

#include <unistd.h>
#include <chrono>
#include <sys/syscall.h>
#include "guest.h"

extern "C" {
extern const struct RecompTableEntry {
    uint32_t va;
    RecompFn fn;
} g_recomp_table[];
extern const uint32_t g_recomp_count;
#define EXTRA_IMAGES(X) X(physxcore) X(physxcooking) X(physxloader) X(physxextensions) X(nxcharacter) X(apexframework_x86) X(apex_clothing_x86) X(apex_destructible_x86) X(libogg) X(libvorbisfile) X(libvorbis) X(msvcr100) X(msvcp100)  // tools/make_extra_configs.py, Makefile EXTRA_IMAGES
#define EXTRA_DECL(n) extern const struct RecompTableEntry g_recomp_table_##n[] __attribute__((weak)); \
    extern const uint32_t g_recomp_count_##n __attribute__((weak));
EXTRA_IMAGES(EXTRA_DECL)

volatile uint32_t RecompRestrictLo = 0;
volatile uint32_t RecompRestrictHi = 0xffffffffu;
volatile uint32_t RecompTestDetours = 0;
uint8_t* RecompMemoryBase = nullptr;
}

namespace native {

namespace {

constexpr int kHashBits = 19;  // ~190k functions (exe + extra images): load under 40%
struct HashSlot {
    uint32_t va;
    RecompFn fn;
};
HashSlot* g_hash = nullptr;
// Recent targets, direct mapped: (va << 32 | code offset of the function from RecompLookup) words, one relaxed
// 64-bit load/store between threads. Setting lookup_hot_bits (default 12 = 32 KiB, up to 16): ~2000 hot targets
// collide a lot in 4096 entries; each miss is a probe into the 4 MiB table.
uint64_t g_hot[1u << 16];
uint32_t g_hot_shift = 20;

uint32_t HashOf(uint32_t va) { return (va * 2654435761u) >> (32 - kHashBits); }

void BuildHash() {
    g_hot_shift = 32 - uint32_t(std::min(16, std::max(8, SettingInt("lookup_hot_bits", 12))));
    g_hash = static_cast<HashSlot*>(calloc(size_t(1) << kHashBits, sizeof(HashSlot)));
    for (uint32_t i = 0; i < g_recomp_count; ++i) {
        uint32_t h = HashOf(g_recomp_table[i].va);
        while (g_hash[h].va) h = (h + 1) & ((1u << kHashBits) - 1);
        g_hash[h] = {g_recomp_table[i].va, g_recomp_table[i].fn};
    }
    auto add = [](const RecompTableEntry* table, uint32_t count) {  // extra images
        for (uint32_t i = 0; i < count; ++i) {
            uint32_t h = HashOf(table[i].va);
            while (g_hash[h].va) h = (h + 1) & ((1u << kHashBits) - 1);
            g_hash[h] = {table[i].va, table[i].fn};
        }
    };
#define EXTRA_ADD(n) if (&g_recomp_count_##n && g_recomp_table_##n) add(g_recomp_table_##n, g_recomp_count_##n);
    EXTRA_IMAGES(EXTRA_ADD)
}

}  // namespace

// Ctx of the guest code that most recently called out to the host on this thread/fiber; host callbacks into guest
// code continue below its stack pointer.
thread_local TlState tl_st;
uint32_t g_engine_lo = 0, g_engine_hi = 0;

}  // namespace native

using namespace native;

// ---- runtime call tracing (debug console `fn`): which guest functions are called, how often, with which arguments ----
extern "C" {
volatile int g_recomp_trace = 0;
}
namespace {
std::mutex g_trace_mutex;
struct TraceInfo {
    uint64_t calls = 0;
    uint32_t last_args[6] = {};
    uint32_t last_ecx = 0, last_ret = 0, last_eax = 0, last_edx = 0, last_esi = 0, last_ebx = 0;
    std::map<uint32_t, uint64_t> rets;  // return address -> calls
    bool log = false;                   // every call goes to fnlog.txt
    std::vector<uint32_t> watch;        // guest addresses whose dwords are recorded at each call
    std::string watched;
};
std::map<uint32_t, TraceInfo> g_traced;
}  // namespace
void native::TraceAdd(uint32_t va) {
    std::lock_guard<std::mutex> l(g_trace_mutex);
    g_traced[va];
    g_recomp_trace = 1;
}
void native::TraceWatch(uint32_t va, uint32_t addr) {
    std::lock_guard<std::mutex> l(g_trace_mutex);
    g_traced[va].watch.push_back(addr);
    g_recomp_trace = 1;
}
void native::TraceLog(uint32_t va) {
    std::lock_guard<std::mutex> l(g_trace_mutex);
    g_traced[va].log = true;
    g_recomp_trace = 1;
}
void native::TraceClear() {
    std::lock_guard<std::mutex> l(g_trace_mutex);
    g_traced.clear();
    g_recomp_trace = 0;
}
std::string native::TraceDump(bool reset) {
    std::lock_guard<std::mutex> l(g_trace_mutex);
    std::string out;
    char b[200];
    for (auto& [va, t] : g_traced) {
        snprintf(b, sizeof b, "f_%08x calls %llu eax=%x ecx=%x edx=%x esi=%x ebx=%x ret=%x args %x %x %x %x\n", va, (unsigned long long)t.calls, t.last_eax,
                 t.last_ecx, t.last_edx, t.last_esi, t.last_ebx, t.last_ret, t.last_args[0], t.last_args[1], t.last_args[2], t.last_args[3]);
        out += b;
        if (!t.watched.empty()) out += "    watched: " + t.watched + "\n";
        for (auto& [ra, n] : t.rets) {
            snprintf(b, sizeof b, "    from %08x: %llu\n", ra, (unsigned long long)n);
            out += b;
        }
        if (reset) {
            t.calls = 0;
            t.rets.clear();
        }
    }
    return out;
}
// Heap integrity check (debug): walks region 5's used and free lists and reports overlapping blocks.
extern "C" void RecompTrace(Ctx* c, uint32_t va) {
    std::lock_guard<std::mutex> l(g_trace_mutex);
    auto it = g_traced.find(va);
    if (it == g_traced.end()) return;
    TraceInfo& t = it->second;
    ++t.calls;
    if (t.log) {
        static FILE* f = fopen("fnlog.txt", "w");
        static uint64_t seq = 0;
        fprintf(f, "%llu t%d f_%x esp=%x ebp=%x eax=%x ecx=%x edx=%x esi=%x edi=%x ret=%x a=%x,%x,%x,%x\n", (unsigned long long)seq++, int(gettid()), va, c->esp, c->ebp, c->eax,
                c->ecx, c->edx, c->esi, c->edi, R32(c->esp), R32(c->esp + 4), R32(c->esp + 8), R32(c->esp + 12), R32(c->esp + 16));
        fflush(f);
    }
    t.last_ecx = c->ecx;
    t.last_eax = c->eax;
    t.last_edx = c->edx;
    t.last_esi = c->esi;
    t.last_ebx = c->ebx;
    t.last_ret = R32(c->esp);
    if (t.rets.size() < 16 || t.rets.count(t.last_ret)) ++t.rets[t.last_ret];
    if (!t.watch.empty()) {
        t.watched.clear();
        for (uint32_t a : t.watch) {
            char b[32];
            snprintf(b, sizeof b, "[%x]=%x ", a, R32(a));
            t.watched += b;
        }
    }
    for (int i = 0; i < 6; ++i) t.last_args[i] = R32(c->esp + 4 + 4 * uint32_t(i));
}

extern "C" RecompFn RecompLookup(uint32_t target) {
    // main builds the table before any guest thread exists (RecompLookup(0)), so the hot path is a plain pointer test:
    // call_once is an acquire load on every indirect call (~2% of the render thread).
    if (__builtin_expect(!g_hash, 0)) {
        static std::once_flag once;
        std::call_once(once, BuildHash);
    }
    // The table is 4 MiB (a cache miss per probe on a phone): recent targets first.
    uint64_t* const hot = g_hot;
    const uintptr_t base = reinterpret_cast<uintptr_t>(&RecompLookup);
    const uint32_t hi = (target * 2654435761u) >> g_hot_shift;
    const uint64_t v = __atomic_load_n(&hot[hi], __ATOMIC_RELAXED);
    if (__builtin_expect(uint32_t(v >> 32) == target && target, 1))
        return reinterpret_cast<RecompFn>(base + intptr_t(int32_t(uint32_t(v))));
    for (uint32_t h = HashOf(target);; h = (h + 1) & ((1u << kHashBits) - 1)) {
        if (g_hash[h].va == target) {
            const intptr_t off = reinterpret_cast<intptr_t>(g_hash[h].fn) - intptr_t(base);
            if (off == intptr_t(int32_t(off)))
                __atomic_store_n(&hot[hi], (uint64_t(target) << 32) | uint32_t(int32_t(off)), __ATOMIC_RELAXED);
            return g_hash[h].fn;
        }
        if (!g_hash[h].va) return nullptr;
    }
}

// Thunks are not recompiled (Ghidra marks them as such): `jmp dword ptr [iat]` and `jmp rel32` are followed here.
static uint32_t FollowThunks(uint32_t target) {
    for (int i = 0; i < 8; ++i) {
        if ((target < g_engine_lo || target >= g_engine_hi) && (target < kPhysxBase || target >= kPhysxBase + kExtraReserve)) break;
        if (R8(target) == 0xff && R8(target + 1) == 0x25) {
            target = R32(R32(target + 2));
        } else if (R8(target) == 0xe9) {
            target = target + 5 + R32(target + 1);
        } else {
            break;
        }
    }
    return target;
}


extern "C" void RecompDispatchIc(Ctx* ctx, uint32_t target, uint64_t* ic) {
    // Imports keep their own fast path (probe marks, tracing); only recompiled functions are cached.
    // (the thunk-area test inline: D3D alone makes 20 000-30 000 import calls a frame, all missing this cache)
    RecompFn fn = (target - native::g_thunk_base) >> 4 < 0x10000u ? nullptr : RecompLookup(target);
    if (!fn) {
        RecompDispatch(ctx, target);
        return;
    }
    const intptr_t off = reinterpret_cast<intptr_t>(fn) - reinterpret_cast<intptr_t>(&RecompDispatch);
    if (off == intptr_t(int32_t(off)))
        __atomic_store_n(ic, (uint64_t(target) << 32) | uint32_t(int32_t(off)), __ATOMIC_RELAXED);
    fn(ctx);
}

extern "C" void RecompDispatch(Ctx* ctx, uint32_t target) {
    // Import calls first (D3D alone makes 20 000-30 000 a frame): straight to the handler, no hash probes. A slot's
    // handler is in g_import_fast after its first call unless tracing or profiling needs the slow path.
    if (const uint32_t slot = (target - native::g_thunk_base) >> 4;
        slot < 0x10000u && !(target & 15) && native::g_import_fast[slot] &&
        !native::g_trace_until_ns.load(std::memory_order_relaxed)) {
        native::TlState& t = native::tl_st;  // one TLS access; the probe mark is cached beside the Ctx
        Ctx* saved = t.ctx;
        t.ctx = ctx;
        native::ProbeMark* pm = t.pm ? t.pm : (t.pm = native::ProbeSelf());
        const uint32_t prev = pm->cur.load(std::memory_order_relaxed);
        pm->cur.store(slot + 1, std::memory_order_relaxed);
        native::g_import_fast[slot](ctx);
        pm->cur.store(prev, std::memory_order_relaxed);
        t.ctx = saved;
        return;
    }
    if (native::InImportArea(target)) {
        native::TlState& t = native::tl_st;  // one TLS access; the probe mark is cached beside the Ctx
        Ctx* saved = t.ctx;
        t.ctx = ctx;
        native::ProbeMark* pm = t.pm ? t.pm : (t.pm = native::ProbeSelf());
        const uint32_t prev = pm->cur.load(std::memory_order_relaxed);
        pm->cur.store(((target - native::g_thunk_base) >> 4) + 1, std::memory_order_relaxed);
        native::DispatchImport(ctx, target);
        pm->cur.store(prev, std::memory_order_relaxed);
        t.ctx = saved;
        return;
    }
    if (RecompFn fn = RecompLookup(target)) {
        fn(ctx);
        return;
    }
    uint32_t real = FollowThunks(target);
    if (real != target) {
        if (RecompFn fn = RecompLookup(real)) {
            fn(ctx);
            return;
        }
        target = real;
    }
    Ctx* saved = tl_st.ctx;
    tl_st.ctx = ctx;
    if (!DispatchImport(ctx, target)) {
        // Usually a call through a vtable: show the registers and what the object and its vtable look like.
        Log("bad call to %08x: eax %08x ecx %08x edx %08x ebx %08x esi %08x edi %08x esp %08x", target, ctx->eax, ctx->ecx,
            ctx->edx, ctx->ebx, ctx->esi, ctx->edi, ctx->esp);
        for (uint32_t r : {ctx->eax, ctx->ecx, ctx->edx, ctx->esi}) {
            if (r < 0x400000 || r >= 0x80000000u) continue;  // not pointers (0xcccccccc fill) and may be unmapped
            Log("  [%08x]: %08x %08x %08x %08x %08x %08x", r, R32(r), R32(r + 4), R32(r + 8), R32(r + 12), R32(r + 16),
                R32(r + 20));
        }
        {  // return addresses on the guest stack that point into the images
            for (uint32_t i = 0; i < 48; ++i) {
                uint32_t v = R32(ctx->esp + 4 * i);
                if ((v >= g_engine_lo && v < g_engine_hi) || (v >= kPhysxBase && v < kPhysxBase + kExtraReserve))
                    Log("  stack[%u] = %08x", i, v);
            }
        }
        for (uint32_t r : {ctx->edi, ctx->ebx}) {
            if (r < 0x400000 || r >= 0xfff00000u) continue;  // low values are not pointers and may be unmapped
            for (uint32_t o = 0; o < 0x100; o += 16)
                Log("  edi/ebx %08x: %08x %08x %08x %08x", r + o, R32(r + o), R32(r + o + 4), R32(r + o + 8), R32(r + o + 12));
            break;
        }
        Fatal("call to %08x: neither recompiled nor an import (return address %08x)", target, R32(ctx->esp));
    }
    tl_st.ctx = saved;
}

// Spinlocks for locked operations on misaligned addresses (runtime.h RecompLockAddr), shared by all generated code.
extern "C" uint8_t RecompMisalignedLocks[256] = {};

extern "C" void RecompCpuid(Ctx* ctx) {
    // A plain SSE2 Pentium 4-class CPU: the engine only probes for SSE/SSE2 and the core count.
    switch (ctx->eax) {
        case 0:
            ctx->eax = 1;
            ctx->ebx = 0x756e6547;  // "GenuineIntel"
            ctx->edx = 0x49656e69;
            ctx->ecx = 0x6c65746e;
            break;
        case 1:
            ctx->eax = 0x00000f29;
            ctx->ebx = 0x00010800;
            ctx->ecx = 0x00000001;   // SSE3
            ctx->edx = 0x078bfbffu;  // FPU..SSE2, HTT clear
            break;
        default:
            ctx->eax = ctx->ebx = ctx->ecx = ctx->edx = 0;
    }
}

extern "C" void RecompUnimplemented(Ctx* ctx, uint32_t va, const char* what) {
    Fatal("trap at %08x (%s), esp=%08x", va, what, ctx->esp);
}


// ---- setjmp/longjmp (same scheme as the in-process bridge: slots keyed by the guest jmp_buf) ----
namespace {

constexpr int kJmpSlots = 64;
struct JmpSlots {
    RecompJmpSlot slots[kJmpSlots];
    int next;
};
thread_local JmpSlots* tl_jmp = nullptr;

RecompJmpSlot* FindSlot(uint32_t guest_buf, bool create) {
    if (!tl_jmp) tl_jmp = static_cast<JmpSlots*>(calloc(1, sizeof(JmpSlots)));
    for (auto& s : tl_jmp->slots) {
        if (s.guest_buf == guest_buf) return &s;
    }
    if (!create) return nullptr;
    RecompJmpSlot* s = &tl_jmp->slots[tl_jmp->next];
    tl_jmp->next = (tl_jmp->next + 1) % kJmpSlots;
    s->guest_buf = guest_buf;
    return s;
}

}  // namespace

extern "C" jmp_buf* RecompSetjmpPrepare(Ctx* ctx, uint32_t guest_buf) {
    RecompJmpSlot* s = FindSlot(guest_buf, true);
    s->esp = ctx->esp;
    s->ebp = ctx->ebp;
    s->ebx = ctx->ebx;
    s->esi = ctx->esi;
    s->edi = ctx->edi;
    s->st_top = ctx->st_top;
    s->fpu_cw = ctx->fpu_cw;
    s->value = 0;
    return &s->host;
}

extern "C" void RecompSetjmpResume(Ctx* ctx, uint32_t guest_buf) {
    RecompJmpSlot* s = FindSlot(guest_buf, false);
    ctx->esp = s->esp;
    ctx->ebp = s->ebp;
    ctx->ebx = s->ebx;
    ctx->esi = s->esi;
    ctx->edi = s->edi;
    ctx->st_top = s->st_top;
    ctx->fpu_cw = s->fpu_cw;
    ctx->eax = s->value;
}

extern "C" void RecompLongjmp(Ctx* ctx, uint32_t guest_buf, uint32_t value) {
    RecompJmpSlot* s = FindSlot(guest_buf, false);
    if (!s) RecompUnimplemented(ctx, guest_buf, "longjmp to an unknown jmp_buf");
    s->value = value ? value : 1;
    longjmp(s->host, 1);
}

// ---- C++ exception landings: one host jmp_buf per live EH registration node (runtime.h), per thread ----
namespace {
struct EhSlot {
    jmp_buf host;
    Ctx* guest_ctx;  // the installing function's context: the throw ran on a nested one (GuestCall)
    Ctx* host_ctx;   // tl_st.ctx at the install: the abandoned host frames above it may have changed it
    uint32_t target;
};
thread_local std::unordered_map<uint32_t, EhSlot> tl_eh;  // entries of dead frames stay until their address is reused
}  // namespace

extern "C" jmp_buf* RecompEhPrepare(Ctx* ctx, uint32_t node) {
    {   // how often try blocks are entered (each costs a map lookup and a setjmp)
        static thread_local uint64_t n = 0;
        static thread_local std::chrono::steady_clock::time_point since = std::chrono::steady_clock::now();
        if ((++n & ((1u << 20) - 1)) == 0) {
            const auto now = std::chrono::steady_clock::now();
            native::Log("perf: thread %d entered %u try blocks in %.1f s", int(gettid()), 1u << 20,
                        std::chrono::duration<double>(now - since).count());
            since = now;
        }
    }
    EhSlot& s = tl_eh[node];
    s.guest_ctx = ctx;
    s.host_ctx = tl_st.ctx;
    return &s.host;
}

extern "C" void RecompEhResume(Ctx* ctx, uint32_t node, uint32_t target) {
    auto it = tl_eh.find(node);
    if (it == tl_eh.end()) Fatal("C++ catch for node %08x without a landing (target %08x)", node, target);
    it->second.target = target;
    if (it->second.guest_ctx != ctx) *it->second.guest_ctx = *ctx;
    longjmp(it->second.host, 1);
}

extern "C" void RecompEhLand(Ctx* ctx, uint32_t node) {
    EhSlot& s = tl_eh[node];
    tl_st.ctx = s.host_ctx;
    RecompDispatch(ctx, s.target);
}

namespace native {

uint32_t GuestCall(uint32_t va, std::initializer_list<uint32_t> args, uint32_t ecx, uint32_t* edx_out) {
    RecompFn fn = RecompLookup(va);
    if (!fn) Fatal("GuestCall: %08x is not a recompiled function", va);
    GuestThread* t = CurrentThread();
    Ctx ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.esp = (tl_st.ctx ? tl_st.ctx->esp - 256 : t->stack_hi - 64) & ~15u;
    ctx.fs_base = t->teb;
    ctx.stack_lo = t->stack_lo;  // B* accessors: [ebp + k] on this stack skips TSO ordering
    ctx.stack_hi = t->stack_hi;
    ctx.fpu_cw = 0x027f;
    ctx.ecx = ecx;
    const uint32_t* a = args.end();
    while (a != args.begin()) Push32(&ctx, *--a);
    Push32(&ctx, 0xfffffff0u);  // return address; never jumped to
    Ctx* saved = tl_st.ctx;
    tl_st.ctx = nullptr;
    fn(&ctx);
    tl_st.ctx = saved;
    if (edx_out) *edx_out = ctx.edx;
    return ctx.eax;
}

}  // namespace native

// Debug: OUTLASTRE_SELFTEST=1 runs a few of the exe's own CRT float routines with known inputs (called once the CRT is up).
namespace native {
// GuestCall from a recompiled function's hook: the guest stack below c->esp is free, whatever tl_st.ctx says.
uint32_t GuestCallFrom(Ctx* c, uint32_t va, std::initializer_list<uint32_t> args, uint32_t ecx) {
    Ctx* saved = tl_st.ctx;
    tl_st.ctx = c;
    uint32_t r = GuestCall(va, args, ecx);
    tl_st.ctx = saved;
    return r;
}
static double GuestCallF(uint32_t va, std::initializer_list<uint32_t> args) {
    RecompFn fn = RecompLookup(va);
    if (!fn) return -12345.0;
    GuestThread* t = CurrentThread();
    Ctx ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.esp = (tl_st.ctx ? tl_st.ctx->esp - 256 : t->stack_hi - 64) & ~15u;
    ctx.fs_base = t->teb;
    ctx.stack_lo = t->stack_lo;
    ctx.stack_hi = t->stack_hi;
    ctx.fpu_cw = 0x027f;
    const uint32_t* a = args.end();
    while (a != args.begin()) Push32(&ctx, *--a);
    Push32(&ctx, 0xfffffff0u);
    Ctx* saved = tl_st.ctx;
    tl_st.ctx = nullptr;
    fn(&ctx);
    tl_st.ctx = saved;
    return ctx.st[(ctx.st_top) & 7];
}
void RunSelfTest() {
    static bool done = false;
    if (done || !getenv("OUTLASTRE_SELFTEST")) return;
    done = true;
    const char* tests[] = {"0.707107", "1.4", "-0.5", "123.456", "1e-5", "100", "0.0001", "3.14159265358979", "-42.5e3", "0"};
    for (const char* t : tests) {
        uint32_t p = GuestStrdup(t);
        double r = GuestCallF(0x00e756ee, {p});  // _atof
        Log("selftest _atof(\"%s\") = %.9g", t, r);
    }
}
}  // namespace native

#ifdef RECOMP_NAN_TRIP
namespace native { extern std::atomic<uint64_t> g_frames; }
extern "C" __attribute__((noinline)) void RecompNanHit(uint32_t addr) { asm volatile("" ::: "memory"); }  // gdb: break RecompNanHit
extern "C" void RecompNanTrip(uint32_t addr, uint64_t bits) {
    static const uint64_t after = getenv("OUTLASTRE_NAN_AFTER") ? strtoull(getenv("OUTLASTRE_NAN_AFTER"), nullptr, 10) : 0;
    if (native::g_frames.load() < after) return;
    static std::atomic<int> n{0};
    int k = n++;
    if (k < 20) native::Log("NANSTORE #%d addr=%08x bits=%llx", k, addr, (unsigned long long)bits);
    RecompNanHit(addr);
}
#endif
