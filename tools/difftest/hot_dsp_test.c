// Difftest for src/native/hot_dsp.h: the original x86 code of OLGame.exe f_011176b0 (HdFdn) and f_01116f60 (HdTaps),
// copied from the user's exe by hot_dsp_test.sh, against the native versions on random states and buffers
// (NaN, inf, denormals, -0 mixed in). Floats must match bit for bit, NaNs only as NaN; integers exactly.
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include "../../src/native/hot_dsp.h"
#include "hot_dsp_orig.h"

typedef void (__attribute__((thiscall)) *FnA)(void*, const float*, float*, uint32_t);
typedef void (__attribute__((thiscall)) *FnB)(void*, const float*, float*, float*, uint32_t);

static uint32_t rng = 987654321;
static uint32_t Rand(void) { rng ^= rng << 13; rng ^= rng >> 17; rng ^= rng << 5; return rng; }
static float RandFloat(int wild) {
    uint32_t k = Rand() % 1000, b;
    float v;
    if (wild) {
        if (k < 6) { b = 0x7fc00000u | (Rand() & 0x803fffffu); memcpy(&v, &b, 4); return v; }
        if (k < 12) return (Rand() & 1) ? 1.0f / 0.0f : -1.0f / 0.0f;
        if (k < 18) return (Rand() & 1) ? 0.0f : -0.0f;
        if (k < 24) { b = Rand() & 0x807fffffu; memcpy(&v, &b, 4); return v; }
        if (k < 30) { b = Rand(); memcpy(&v, &b, 4); return v; }
    }
    return ((float)(int32_t)Rand() / 2147483648.0f) * 4.0f;
}
static void MapAt(uint32_t va, uint32_t size) {
    uint32_t page = va & ~0xfffu;
    // a page shared with an earlier mapping is already there: MAP_FIXED_NOREPLACE then fails with EEXIST, fine
    if (mmap((void*)(uintptr_t)page, (va + size - page + 0xfff) & ~0xfffu, PROT_READ | PROT_WRITE | PROT_EXEC,
         MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0) == MAP_FAILED && errno != EEXIST) { perror("mmap"); exit(2); }
}
static int IsNan(uint32_t b) { return (b & 0x7f800000u) == 0x7f800000u && (b & 0x7fffffu); }
// n floats, same bits or both NaN
static int FloatsEq(const float* a, const float* b, int n) {
    for (int i = 0; i < n; ++i) {
        uint32_t x, y; memcpy(&x, a + i, 4); memcpy(&y, b + i, 4);
        if (x != y && !(IsNan(x) && IsNan(y))) return 0;
    }
    return 1;
}

#define SLACK 64
enum { MAXN = 200 };
struct A { uint32_t t[24]; float buf[4][MAXN + SLACK]; float in[MAXN + 8], out[MAXN + 8]; };
static struct A *a1, *a2;

static int TestA(int wild, FnA orig) {
    memset(a1, 0, sizeof *a1);
    uint32_t cnt = Rand() % 150 + ((Rand() & 7) ? 0 : 1);
    for (int i = 0; i < 4; ++i) {
        uint32_t len = (Rand() & 3) ? Rand() % 70 + 4 : Rand() % 5 + 1, pos = Rand() % len;
        a1->t[3 * i] = len; a1->t[3 * i + 2] = pos;
        for (int j = 0; j < MAXN + SLACK; ++j) a1->buf[i][j] = RandFloat(wild);
    }
    HdF* tf = (HdF*)a1->t;
    for (int i = 0; i < 4; ++i) {
        tf[12 + 3 * i] = RandFloat(wild);
        tf[13 + 3 * i] = (Rand() % 50 == 0 && wild) ? RandFloat(1) : RandFloat(0) * 0.25f;
        tf[14 + 3 * i] = (Rand() % 50 == 0 && wild) ? RandFloat(1) : RandFloat(0) * 0.25f;
    }
    for (int j = 0; j < MAXN + 8; ++j) { a1->in[j] = RandFloat(wild); a1->out[j] = RandFloat(wild); }
    *a2 = *a1;
    for (int i = 0; i < 4; ++i) { a1->t[3 * i + 1] = (uint32_t)(uintptr_t)a1->buf[i]; a2->t[3 * i + 1] = (uint32_t)(uintptr_t)a2->buf[i]; }
    uint32_t off = Rand() % 4;  // unaligned in/out
    orig(a1->t, a1->in + off, a1->out + off, cnt);
    HdV4 h = {-0.5f, -0.5f, -0.5f, -0.5f};
    HdFdn(a2->t, a2->in + off, a2->out + off, cnt, h, 1.0f, -1.0f);
    int ok = 1;
    for (int i = 0; i < 4; ++i) ok &= a1->t[3 * i] == a2->t[3 * i] && a1->t[3 * i + 2] == a2->t[3 * i + 2];
    ok &= FloatsEq((float*)((char*)a1->t + 48), (float*)((char*)a2->t + 48), 12);
    ok &= FloatsEq(&a1->buf[0][0], &a2->buf[0][0], 4 * (MAXN + SLACK)) && FloatsEq(a1->out, a2->out, MAXN + 8);
    return ok;
}

struct B { uint8_t t[0x314]; float in[400] __attribute__((aligned(16))), o0[400] __attribute__((aligned(16))),
           o1[400] __attribute__((aligned(16))), buf[4096] __attribute__((aligned(16))); };
static struct B *b1, *b2;

static int TestB(int wild, FnB orig) {
    memset(b1, 0, sizeof *b1);
    uint32_t len = (Rand() % 20 + 2) * 4, cnt = Rand() % 100 + ((Rand() & 7) ? 0 : 1);
    *(uint32_t*)b1->t = len;
    *(uint32_t*)(b1->t + 8) = (Rand() % (len / 4)) * 4;
    uint32_t n0 = Rand() % 64 + 1, n1 = (Rand() & 1) ? n0 : Rand() % 64 + 1;
    if (Rand() & 3) { n0 &= ~3u; n1 &= ~3u; if (!n0) n0 = 4; if (!n1) n1 = 4; }
    *(uint16_t*)(b1->t + 0x310) = n0; *(uint16_t*)(b1->t + 0x312) = n1;
    *(uint16_t*)(b1->t + 0x30c) = Rand() % n0; *(uint16_t*)(b1->t + 0x30e) = Rand() % n1;
    for (int i = 0; i < 128; ++i) {
        ((float*)(b1->t + 0xc))[i] = RandFloat(wild) * 0.3f;
        ((uint16_t*)(b1->t + 0x20c))[i] = (Rand() % (len / 4)) * 4;
        if (!(Rand() & 3)) ((uint16_t*)(b1->t + 0x20c))[i] = len - 4;  // pos + 4 == len: wrap cases
    }
    for (int j = 0; j < 4096; ++j) b1->buf[j] = RandFloat(wild);
    for (int j = 0; j < 400; ++j) { b1->in[j] = RandFloat(wild); b1->o0[j] = RandFloat(wild); b1->o1[j] = RandFloat(wild); }
    *b2 = *b1;
    *(uint32_t*)(b1->t + 4) = (uint32_t)(uintptr_t)b1->buf; *(uint32_t*)(b2->t + 4) = (uint32_t)(uintptr_t)b2->buf;
    orig(b1->t, b1->in, b1->o0, b1->o1, cnt);
    HdTaps(b2->t, b2->in, b2->o0, b2->o1, cnt);
    *(uint32_t*)(b2->t + 4) = *(uint32_t*)(b1->t + 4);  // the two buffers differ
    int ok = !memcmp(b1->t, b2->t, 0x314);
    ok &= FloatsEq(b1->o0, b2->o0, 400) && FloatsEq(b1->o1, b2->o1, 400) && FloatsEq(b1->buf, b2->buf, 4096);
    return ok;
}

// f_010fa3c0 (FFT, includes the f_010fa2a0 bit reversal): n floats at 16-byte aligned data, twiddle tables and the nibble
// bit-reverse table at their fixed addresses (filled with random floats, the wide mapped area is read past the tables).
typedef void (*FnC)(int32_t, float*);
enum { MAXC = 8192, GUARD = 32 };
static float *c1, *c2;
static int TestC(int wild, FnC orig, int fresh) {  // the tables are refilled per case so NaNs in them stay in the wild cases
    if (fresh) {
        float* t = (float*)(uintptr_t)0x1aa8000;
        for (int i = 0; i < 0x16000 / 4; ++i) t[i] = RandFloat(wild) * 0.25f;
        for (int i = 0; i < 16; ++i) { int r = 0; for (int b = 0; b < 4; ++b) if (i >> b & 1) r |= 8 >> b; ((uint8_t*)(uintptr_t)0x1ab3020)[i] = r; }
    }
    int L = 4 + Rand() % 10;
    int32_t n = 1 << L;
    for (int j = 0; j < MAXC + 2 * GUARD; ++j) c1[j] = RandFloat(wild);
    memcpy(c2, c1, (MAXC + 2 * GUARD) * 4);
    orig(n, c1 + GUARD);
    HdFft(n, c2 + GUARD);
    return FloatsEq(c1, c2, MAXC + 2 * GUARD);
}

// f_011035c0 (HdChain), usercall: eax = coef, edi = state, stack obj and count.
struct D { uint32_t buf; uint8_t pad[8]; uint16_t stride, len; float state[16], coef[5], data[1200]; };
static struct D *d1, *d2;
static void CallD(uint32_t va, const float* cf, float* st, void* obj, uint32_t count) {
    uint32_t fn = va;
    __asm__ volatile("push %%ebx\n push %%esi\n call *%%edx\n add $8, %%esp" ::
        "a"(cf), "D"(st), "S"(obj), "b"(count), "d"(fn) : "ecx", "memory", "cc", "xmm0", "xmm1", "xmm2", "xmm3", "xmm4", "xmm5", "xmm6", "xmm7");
}
static int TestD(int wild, uint32_t va) {
    memset(d1, 0, sizeof *d1);
    uint32_t cnt = Rand() % 5;
    d1->stride = Rand() % 100; d1->len = (Rand() & 3) ? Rand() % 70 : Rand() % 5;
    for (int i = 0; i < 16; ++i) d1->state[i] = RandFloat(wild);
    for (int i = 0; i < 5; ++i) d1->coef[i] = RandFloat(wild) * 0.3f;
    for (int i = 0; i < 1200; ++i) d1->data[i] = RandFloat(wild);
    *d2 = *d1;
    d1->buf = (uint32_t)(uintptr_t)d1->data; d2->buf = (uint32_t)(uintptr_t)d2->data;
    CallD(va, d1->coef, d1->state, d1, cnt);
    HdChain(d2->coef, d2->state, (uint8_t*)d2, cnt);
    d2->buf = d1->buf;
    if (getenv("DBG")) printf("cnt=%u stride=%u len=%u st %d data %d\n", cnt, d1->stride, d1->len, FloatsEq(d1->state, d2->state, 16), FloatsEq(d1->data, d2->data, 1200));
    return FloatsEq(d1->state, d2->state, 16) && FloatsEq(d1->data, d2->data, 1200) && d1->len == d2->len;
}

// E: f_010c28e0 (4-wide, block = 1) / f_010c2360 (scalar) biquad: matrix at +0, coefficients at +0x80, state pointer
// at +0xa0; random buffer alignment, length and filter index.
typedef void (__attribute__((thiscall)) *FnE)(void*, float*, uint32_t, uint32_t);
struct E { float m[32]; float k[8]; uint32_t sp, pad[3]; float st[16]; float buf[160]; };
static struct E *e1, *e2;
static int TestE(int wild, uint32_t va, int block) {
    float* f = (float*)e1;
    for (unsigned i = 0; i < sizeof *e1 / 4; ++i) f[i] = RandFloat(wild);
    const uint32_t idx = Rand() % 4, n = Rand() % 140, off = Rand() % 8;
    memcpy(e2, e1, sizeof *e1);
    e1->sp = (uint32_t)(uintptr_t)e1->st; e2->sp = (uint32_t)(uintptr_t)e2->st;
    ((FnE)(uintptr_t)va)(e1, e1->buf + off, n, idx);
    if (block) HdBiquadBlock(e2->m, e2->st + 4 * idx, e2->buf + off, (uint32_t)(uintptr_t)(e2->buf + off), n);
    else HdBiquad(e2->k, e2->st + 4 * idx, e2->buf + off, n);
    return FloatsEq(e1->st, e2->st, 16) && FloatsEq(e1->buf, e2->buf, 160);
}

int main(int argc, char** argv) {
    long n = argc > 1 ? atol(argv[1]) : 200000;
    MapAt(0x1116000, 0x2000); memcpy((void*)(uintptr_t)kAVa, kA, sizeof kA);
    memcpy((void*)(uintptr_t)kBVa, kB, sizeof kB);
    for (unsigned i = 0; i < sizeof kConsts / sizeof kConsts[0]; ++i) {
        MapAt(kConsts[i].va, 16);
        memcpy((void*)(uintptr_t)kConsts[i].va, kConsts[i].bytes, 16);
    }
    MapAt(0x10fa000, 0x1000); memcpy((void*)(uintptr_t)kCVa, kC, sizeof kC);
    MapAt(0x1aa8000, 0x18000);
    c1 = aligned_alloc(16, (MAXC + 2 * GUARD) * 4); c2 = aligned_alloc(16, (MAXC + 2 * GUARD) * 4);
    MapAt(0x1103000, 0x1000); memcpy((void*)(uintptr_t)kDVa, kD, sizeof kD);
    d1 = malloc(sizeof *d1); d2 = malloc(sizeof *d2);
    MapAt(0x10c2000, 0x1000); memcpy((void*)(uintptr_t)kEVa, kE, sizeof kE);
    e1 = aligned_alloc(16, sizeof *e1); e2 = aligned_alloc(16, sizeof *e2);
    a1 = malloc(sizeof *a1); a2 = malloc(sizeof *a2);
    b1 = aligned_alloc(16, sizeof *b1); b2 = aligned_alloc(16, sizeof *b2);
    volatile uint32_t vaA = kAVa, vaB = kBVa;  // opaque to the optimizer
    long badA = 0, badB = 0, badC = 0, badD = 0, badE = 0; volatile uint32_t vaC = 0x10fa3c0;
    for (long it = 0; it < n; ++it) {
        int wild = (it & 3) == 0;
        if (!TestA(wild, (FnA)(uintptr_t)vaA) && ++badA <= 3) printf("MISMATCH A case %ld wild %d\n", it, wild);
        if (!TestB(wild, (FnB)(uintptr_t)vaB) && ++badB <= 3) printf("MISMATCH B case %ld wild %d\n", it, wild);
        if (!TestC(wild, (FnC)(uintptr_t)vaC, 1) && ++badC <= 3) printf("MISMATCH C case %ld wild %d\n", it, wild);
        if (!TestD(wild, kDVa) && ++badD <= 3) printf("MISMATCH D case %ld wild %d\n", it, wild);
        if (!TestE(wild, 0x10c28e0u, 1) && ++badE <= 3) printf("MISMATCH E4 case %ld wild %d\n", it, wild);
        if (!TestE(wild, 0x10c2360u, 0) && ++badE <= 3) printf("MISMATCH E1 case %ld wild %d\n", it, wild);
    }
    printf("%ld cases each: reverb A %ld, B %ld mismatches, FFT %ld, filter %ld, biquad %ld\n", n, badA, badB, badC, badD, badE);
    return badA || badB || badC || badD || badE;
}
