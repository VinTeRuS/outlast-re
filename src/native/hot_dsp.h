// Native versions of hot FMOD DSP routines of OLGame.exe (reverb, FFT, filter), the top of the gameplay CPU profile as
// recompiled SSE. Same operation order as the original MSVC code (no reassociation, no FMA), so results match
// bit for bit except the payload of NaNs. Difftest: tools/difftest/hot_dsp_test.sh. Core functions take host
// pointers; HD_PTR maps a guest address (identity in the difftest).
#ifndef OUTLASTRE_HOT_DSP_H
#define OUTLASTRE_HOT_DSP_H
#include <stdint.h>
#include <string.h>

#if defined(__clang__)
#pragma clang fp contract(off)
#endif
#ifndef HD_PTR
#define HD_PTR(a) ((float*)(uintptr_t)(a))
#endif

typedef float HdV4 __attribute__((vector_size(16)));
typedef float HdV4U __attribute__((vector_size(16), aligned(4), may_alias));
typedef float HdF __attribute__((may_alias));  // the state words are floats inside a uint32 view
static inline HdV4 HdLd(const float* p) { return *(const HdV4U*)p; }
static inline void HdSt(float* p, HdV4 v) { *(HdV4U*)p = v; }
static inline HdV4 HdBc(float f) { return (HdV4){f, f, f, f}; }
// shufps dst, src, imm: lanes 0,1 from a, lanes 2,3 from b
#define HD_SHUF(a, b, i0, i1, i2, i3) __builtin_shufflevector(a, b, i0, i1, (i2) + 4, (i3) + 4)
// the original's horizontal sum: (t3 + t1) + (t2 + t0)
static inline float HdHsum(HdV4 t) { return (t[3] + t[1]) + (t[2] + t[0]); }

// f_011176b0 (thiscall, stdcall args in, out, count): four delay lines {len, buf, pos} at t[0..11], one-pole filter
// per line (state/coef/-coef at t[12..23] in steps of 3), 4x4 mix, mixed into out. h = the 4-lane mix constant,
// k0/k1 = the +1/-1 output signs.
static inline void HdFdn(uint32_t* t, const float* in, float* out, uint32_t count, HdV4 h, float k0, float k1) {
    float* B[4];
    for (int i = 0; i < 4; ++i) B[i] = HD_PTR(t[3 * i + 1]);
    HdF* tf = (HdF*)t;
    HdV4 s = {tf[12], tf[15], tf[18], tf[21]}, c = {tf[13], tf[16], tf[19], tf[22]};
    HdV4 n = {-tf[14], -tf[17], -tf[20], -tf[23]}, kk = {k0, k1, k0, k1};
    do {
        uint32_t k = count;
        for (int i = 0; i < 4; ++i) { uint32_t r = t[3 * i] - t[3 * i + 2]; if (r < k) k = r; }
        uint32_t nv = k >> 2;
        for (uint32_t j = 0; j < nv; ++j) {
            float *p0 = B[0] + t[2], *p1 = B[1] + t[5], *p2 = B[2] + t[8], *p3 = B[3] + t[11];
            HdV4 a = HdLd(p0), b = HdLd(p1), cc = HdLd(p2), d = HdLd(p3);
            HdV4 x1 = HD_SHUF(a, b, 0, 1, 0, 1), x2 = HD_SHUF(a, b, 2, 3, 2, 3);
            HdV4 x3 = HD_SHUF(cc, d, 0, 1, 0, 1), x4 = HD_SHUF(cc, d, 2, 3, 2, 3);
            HdV4 y0 = HD_SHUF(x1, x3, 0, 2, 0, 2) * c + n * s;
            HdV4 y1 = y0 * n + HD_SHUF(x1, x3, 1, 3, 1, 3) * c;
            HdV4 y2 = HD_SHUF(x2, x4, 0, 2, 0, 2) * c + y1 * n;
            HdV4 y3 = HD_SHUF(x2, x4, 1, 3, 1, 3) * c + y2 * n;
            HdV4 u0 = HD_SHUF(y0, y1, 0, 1, 0, 1), u1 = HD_SHUF(y0, y1, 2, 3, 2, 3);
            HdV4 u2 = HD_SHUF(y2, y3, 0, 1, 0, 1), u3 = HD_SHUF(y2, y3, 2, 3, 2, 3);
            HdV4 l0 = HD_SHUF(u0, u2, 0, 2, 0, 2), l1 = HD_SHUF(u0, u2, 1, 3, 1, 3);
            HdV4 l2 = HD_SHUF(u1, u3, 0, 2, 0, 2), l3 = HD_SHUF(u1, u3, 1, 3, 1, 3);
            HdV4 o = HdLd(out);
            HdSt(out, ((l0 + l2) + o) - (l1 + l3));
            HdV4 base = (((l0 + l1) + l2) + l3) * h + HdLd(in);
            HdSt(p0, base + l1); HdSt(p1, base + l2); HdSt(p2, base + l3); HdSt(p3, base + l0);
            for (int i = 0; i < 4; ++i) t[3 * i + 2] += 4;
            s = y3; in += 4; out += 4;
        }
        for (uint32_t j = nv * 4; j < k; ++j) {
            HdV4 v = {B[0][t[2]], B[1][t[5]], B[2][t[8]], B[3][t[11]]};
            HdV4 y = v * c + n * s;
            out[0] = out[0] + HdHsum(kk * y);
            HdV4 z = HdBc(HdHsum(h * y)) + y;
            HdV4 w = HD_SHUF(z, z, 1, 2, 3, 0) + HdBc(in[0]);
            for (int i = 0; i < 4; ++i) { B[i][t[3 * i + 2]] = w[i]; t[3 * i + 2]++; }
            s = y; in++; out++;
        }
        for (int i = 0; i < 4; ++i) if (t[3 * i + 2] == t[3 * i]) t[3 * i + 2] = 0;
        count -= k;
    } while (count);
    tf[12] = s[0]; tf[15] = s[1]; tf[18] = s[2]; tf[21] = s[3];
}

// f_01116f60 (thiscall; in, out0, out1, count; all 16-byte aligned): multi-tap delay. Input blocks of 4 floats
// are appended to a ring buffer {len, buf, wpos} at t+0; two tap sets (n0/n1 taps at +0x310/+0x312, weights +0xc /
// +0x10c, ring positions +0x20c / +0x28c as u16) each sum buf[pos] * weight into out0 / out1. Chunks shorter than 4
// are skipped like the original does, positions are advanced even when a tap set is longer than the other.
static inline void HdTaps(uint8_t* t, const float* in, float* o0, float* o1, uint32_t count) {
    uint32_t* len = (uint32_t*)t; float* buf = HD_PTR(len[1]); uint32_t* w = len + 2;
    float *wt0 = (float*)(t + 0xc), *wt1 = (float*)(t + 0x10c);
    uint16_t *p0 = (uint16_t*)(t + 0x20c), *p1 = (uint16_t*)(t + 0x28c);
    uint16_t *i0 = (uint16_t*)(t + 0x30c), *i1 = (uint16_t*)(t + 0x30e);
    uint32_t n0 = *(uint16_t*)(t + 0x310), n1 = *(uint16_t*)(t + 0x312);
    uint32_t vt = ((n0 < n1 ? n0 : n1) >> 2) * 4;
    if (!count) return;
    do {
        uint32_t A = *len - p0[*i0], B = *len - p1[*i1], C = *len - *w;
        uint32_t m = A < B ? A : B; if (C < m) m = C;
        uint32_t K = count < m ? count : m;
        for (uint32_t it = K >> 2; it; --it) {
            HdSt(buf + *w, HdLd(in)); in += 4; *w += 4;
            HdV4 a0 = {0, 0, 0, 0}, a1 = a0;
            for (uint32_t g = 0; g < vt; g += 4) {
                HdV4 q0 = HdLd(buf + p0[g]) * HdBc(wt0[g]) + a0;
                q0 = q0 + HdLd(buf + p0[g + 1]) * HdBc(wt0[g + 1]);
                q0 = q0 + HdLd(buf + p0[g + 2]) * HdBc(wt0[g + 2]);
                a0 = HdLd(buf + p0[g + 3]) * HdBc(wt0[g + 3]) + q0;
                HdV4 q1 = HdLd(buf + p1[g]) * HdBc(wt1[g]) + a1;
                q1 = q1 + HdLd(buf + p1[g + 1]) * HdBc(wt1[g + 1]);
                q1 = q1 + HdLd(buf + p1[g + 2]) * HdBc(wt1[g + 2]);
                a1 = HdLd(buf + p1[g + 3]) * HdBc(wt1[g + 3]) + q1;
                for (int j = 0; j < 4; ++j) { p0[g + j] += 4; p1[g + j] += 4; }
            }
            for (uint32_t i = vt; i < n0; ++i) { a0 = a0 + HdLd(buf + p0[i]) * HdBc(wt0[i]); p0[i] += 4; }
            for (uint32_t i = vt; i < n1; ++i) { a1 = a1 + HdLd(buf + p1[i]) * HdBc(wt1[i]); p1[i] += 4; }
            HdSt(o0, a0); HdSt(o1, a1); o0 += 4; o1 += 4;
        }
        uint32_t e = *i0;
        if (p0[e] == *len) { p0[e] = 0; *i0 = (uint16_t)((uint16_t)(e + 1) % n0); }
        e = *i1;
        if (p1[e] == *len) { p1[e] = 0; *i1 = (uint16_t)((uint16_t)(e + 1) % n1); }
        if (*w == *len) *w = 0;
        count -= K;
    } while (count);
}

// f_010fa2a0 (cdecl d, n, s): the FFT's bit-reversal permutation (nibble table at 0x1ab3020, 16-byte aligned d).
static inline void HdBitRev(float* d, int32_t n, int32_t s) {
    const uint8_t* br = (const uint8_t*)HD_PTR(0x1ab3020);
    int32_t q4 = (n + (n < 0 ? 3 : 0)) >> 2, lim = (n + (n < 0 ? 7 : 0)) >> 3, i = 0;
    float* r = d + (n >> 1);
    HdV4 a, b, c;
    uint32_t ix;
#define HD_BRIDX ix = (uint32_t)((((br[(i >> 4) & 15] | br[i & 15] << 4) << 4) | br[i >> 8]) >> (s & 31))
    do {
        a = HdLd(r - 4);
        HD_BRIDX;
        r -= 4; i += 2;
        c = HdLd(d + ix);
        b = HD_SHUF(a, c, 2, 3, 2, 3);
        HdSt(d + ix, b);
        ix |= (uint32_t)q4;
        a = HD_SHUF(a, c, 0, 1, 0, 1);
        float* m = d + ix;
        if ((uintptr_t)r > (uintptr_t)m) {
            b = HdLd(m);
            c = HD_SHUF(a, b, 0, 1, 2, 3);
            b = HD_SHUF(b, a, 0, 1, 2, 3);
            a = b;
            HdSt(m, c);
        }
        HdSt(r, a);
    } while (i < lim);
    do {
        HD_BRIDX;
        r -= 4; i += 2;
        float* m = d + ix;
        if ((uintptr_t)r > (uintptr_t)m) {
            b = HdLd(m - 2);
            a = HdLd(r);
            c = HD_SHUF(b, a, 0, 1, 2, 3);
            HdSt(m - 2, c);
            a = HD_SHUF(a, b, 0, 1, 2, 3);
            HdSt(r, a);
        }
    } while ((uintptr_t)r > (uintptr_t)d);
#undef HD_BRIDX
}

// f_010fa3c0 (cdecl n, d): FMOD's in-place complex FFT of n floats (n/2 complex, power of two, 16-byte aligned d):
// scalar twiddle passes, vector radix butterflies, bit reversal, scalar recombination, with the twiddles at
// 0x1ab1010 (+0x1000 bytes) and 0x1ab2020. Ported instruction by instruction (the vector block is generated from the
// original's shuffles), including reads that run past the table end.
static inline void HdFft(int32_t n, float* d) {
    float* const tab = HD_PTR(0x1ab1010);
    float* const tab2 = HD_PTR(0x1ab2020);
    const HdV4 cA = {1, 1, -1, -1}, cB = {-1, -1, 1, 1}, cC = {-1, 1, 1, -1}, cD = {1, -1, -1, 1};
    const HdV4 cE = HdBc(0.707106769f);
    const float ka = 0x1.87de2ap-2f, kb = 0x1.d906bcp-1f;
    const HdV4 cF = {ka, kb, ka, kb}, cG = {-ka, kb, ka, -kb}, cH = {kb, ka, kb, ka}, cI = {-kb, ka, kb, -ka};
    if (!n) return;  // the original would spin
    uint32_t m = 16; int32_t L = 4;
    if (!(n & 16)) do { ++L; m = m << 1 | m >> 31; } while (!((uint32_t)n & m));
    const int32_t s = 13 - L, h = n >> 1;
    const int32_t sz = 2 << s;  // twiddle step in floats
    float* const lim = d + (h >> 1);
    float* e = d + h - 3;
    const float* t = tab;
    do {
        float c = t[0], sn = t[1], a = e[0], b = e[2];
        float r0 = sn * b + c * a, r1 = c * b - sn * a;
        e[0] = r0; e[2] = r1;
        e -= 4; t += sz;
    } while ((uintptr_t)e >= (uintptr_t)lim);
    do {
        float c = t[1], sn = t[0], a = e[0], b = e[2];
        float r0 = sn * b + c * a, r1 = c * b - sn * a;
        e[0] = r0; e[2] = r1;
        e -= 4; t -= sz;
    } while ((uintptr_t)e >= (uintptr_t)d);
    e = d + h - 4;
    float* p = d;
    t = tab;
    do {
        float c = t[0], sn = t[1], d0 = p[0], d2 = p[2], e0 = e[0], e2 = e[2];
        e[2] = c * d2 + sn * d0;
        e[0] = sn * d2 - c * d0;
        t += sz;
        float c2 = t[0], s2 = t[1];
        p[0] = c2 * e2 - s2 * e0;
        p[2] = s2 * e2 + c2 * e0;
        e -= 4; p += 4;
    } while ((uintptr_t)e >= (uintptr_t)lim);
    HdV4 x0, x1, x2, x3, x4 = cB, x5 = cA, x6, x7;
    const int32_t stages = 7 - s;
    for (int32_t k = 0; k < stages; ++k) {
        const int32_t hd = h >> k, tstep = 4 << (k + s);
        float* blk = d;
        for (int32_t cnt = 1 << k; cnt; --cnt) {
            float* p = blk + hd - 4; float* q = blk + (hd >> 1) - 4;
            const float* t = tab;
            do {
                x3 = HdLd(p);
                x1 = HdLd(q);
                x0 = x3;
                x0 = HD_SHUF(x0, x1, 0, 3, 1, 3);
                x2 = x3;
                x2 = HD_SHUF(x2, x1, 1, 2, 0, 2);
                x0 = x0 - x2;
                x2 = x1;
                x2 = HD_SHUF(x2, x3, 1, 3, 0, 2);
                x1 = HD_SHUF(x1, x3, 0, 2, 1, 3);
                x2 = HD_SHUF(x2, x2, 2, 0, 3, 1);
                x1 = HD_SHUF(x1, x1, 2, 0, 3, 1);
                x1 = x1 + x2;
                HdSt(p, x1);
                x1 = HdLd(t);
                x2 = x1;
                x2 = HD_SHUF(x2, x1, 1, 1, 1, 1);
                x3 = x0;
                x3 = HD_SHUF(x3, x0, 0, 3, 1, 2);
                x2 = x2 * x3;
                x1 = HD_SHUF(x1, x1, 0, 0, 0, 0);
                x0 = HD_SHUF(x0, x0, 1, 2, 0, 3);
                x2 = x2 * x5;
                x1 = x1 * x0;
                x2 = x2 + x1;
                HdSt(q, x2);
                t += tstep; p -= 4; q -= 4;
            } while ((uintptr_t)t < (uintptr_t)(tab + 1024));
            do {
                x3 = HdLd(p);
                x1 = HdLd(q);
                x0 = x3;
                x0 = HD_SHUF(x0, x1, 0, 2, 0, 3);
                x2 = x3;
                x2 = HD_SHUF(x2, x1, 1, 3, 1, 2);
                x0 = x0 - x2;
                x2 = x1;
                x2 = HD_SHUF(x2, x3, 1, 3, 0, 2);
                x1 = HD_SHUF(x1, x3, 0, 2, 1, 3);
                x2 = HD_SHUF(x2, x2, 2, 0, 3, 1);
                x1 = HD_SHUF(x1, x1, 2, 0, 3, 1);
                x1 = x1 + x2;
                HdSt(p, x1);
                x1 = HdLd(t);
                x2 = x1;
                x2 = HD_SHUF(x2, x1, 1, 1, 1, 1);
                x3 = x0;
                x3 = HD_SHUF(x3, x0, 1, 2, 0, 3);
                x2 = x2 * x3;
                x1 = HD_SHUF(x1, x1, 0, 0, 0, 0);
                x0 = HD_SHUF(x0, x0, 0, 3, 1, 2);
                x2 = x2 * x4;
                x1 = x1 * x0;
                x2 = x2 + x1;
                HdSt(q, x2);
                t -= tstep; p -= 4; q -= 4;
            } while ((uintptr_t)t > (uintptr_t)tab);
            blk += hd;
        }
    }
    if (h > 0) {
        x6 = cC; x5 = cD; x7 = cE;
        float* e = d + 12;
        for (uint32_t it = ((uint32_t)(h - 1) >> 5) + 1; it; --it) {
            x2 = HdLd(e + -12);
            x1 = HdLd(e + 4);
            x0 = x1;
            x0 = HD_SHUF(x0, x2, 0, 2, 1, 3);
            x1 = HD_SHUF(x1, x2, 1, 3, 0, 2);
            x2 = x1;
            x1 = x0;
            x1 = x1 - x2;
            x0 = HD_SHUF(x0, x0, 0, 2, 1, 3);
            x2 = HD_SHUF(x2, x2, 0, 2, 1, 3);
            x2 = x2 + x0;
            x0 = x1;
            x0 = HD_SHUF(x0, x1, 0, 2, 1, 3);
            x0 = x0 * cF;
            x1 = HD_SHUF(x1, x1, 1, 3, 0, 2);
            x1 = x1 * cI;
            x0 = x0 + x1;
            HdSt(e + -12, x0);
            x0 = HdLd(e + 8);
            x1 = x0;
            HdSt(e + 4, x2);
            x2 = HdLd(e + -8);
            x0 = HD_SHUF(x0, x2, 1, 3, 0, 2);
            x1 = HD_SHUF(x1, x2, 0, 2, 1, 3);
            x2 = x0;
            x0 = x1;
            x0 = x0 - x2;
            x1 = HD_SHUF(x1, x1, 0, 2, 1, 3);
            x3 = HdLd(e);
            x2 = HD_SHUF(x2, x2, 0, 2, 1, 3);
            x2 = x2 + x1;
            x1 = x0;
            x1 = HD_SHUF(x1, x0, 1, 2, 1, 2);
            x0 = HD_SHUF(x0, x0, 0, 3, 0, 3);
            x1 = x1 * x6;
            x1 = x1 + x0;
            HdSt(e + 8, x2);
            x2 = HdLd(e + -4);
            x1 = x1 * x7;
            HdSt(e + -8, x1);
            x1 = HdLd(e + 12);
            x0 = x1;
            x0 = HD_SHUF(x0, x2, 0, 2, 1, 3);
            x1 = HD_SHUF(x1, x2, 1, 3, 0, 2);
            x2 = x1;
            x1 = x0;
            x1 = x1 - x2;
            x0 = HD_SHUF(x0, x0, 0, 2, 1, 3);
            x2 = HD_SHUF(x2, x2, 0, 2, 1, 3);
            x2 = x2 + x0;
            x0 = x1;
            x0 = HD_SHUF(x0, x1, 0, 2, 1, 3);
            x0 = x0 * cH;
            HdSt(e + 12, x2);
            x1 = HD_SHUF(x1, x1, 1, 3, 0, 2);
            x1 = x1 * cG;
            x0 = x0 + x1;
            HdSt(e + -4, x0);
            x0 = HdLd(e + 16);
            x1 = x0;
            x2 = x0;
            x2 = HD_SHUF(x2, x3, 1, 3, 1, 2);
            x1 = HD_SHUF(x1, x3, 0, 2, 0, 3);
            x1 = x1 - x2;
            x2 = x0;
            x0 = HD_SHUF(x0, x3, 1, 3, 0, 2);
            x2 = HD_SHUF(x2, x3, 0, 2, 1, 3);
            x3 = HdLd(e + -12);
            x0 = HD_SHUF(x0, x0, 0, 2, 1, 3);
            x2 = HD_SHUF(x2, x2, 0, 2, 1, 3);
            x0 = x0 + x2;
            HdSt(e + 16, x0);
            x0 = HdLd(e + -4);
            x2 = x0;
            x2 = HD_SHUF(x2, x3, 0, 2, 1, 3);
            x0 = HD_SHUF(x0, x3, 1, 3, 0, 2);
            x3 = x0;
            x0 = x2;
            x0 = x0 - x3;
            x3 = HD_SHUF(x3, x3, 0, 2, 1, 3);
            x2 = HD_SHUF(x2, x2, 0, 2, 1, 3);
            x7 = cE;
            x3 = x3 + x2;
            x1 = HD_SHUF(x1, x1, 0, 3, 1, 2);
            x2 = x0;
            x2 = HD_SHUF(x2, x0, 1, 3, 1, 2);
            x2 = x2 * x6;
            x0 = HD_SHUF(x0, x0, 0, 2, 0, 3);
            x2 = x2 + x0;
            x2 = x2 * x7;
            HdSt(e + -12, x2);
            HdSt(e + -4, x3);
            x3 = HdLd(e + -8);
            x2 = x3;
            x2 = HD_SHUF(x2, x1, 1, 2, 1, 3);
            x0 = x3;
            x0 = HD_SHUF(x0, x1, 0, 3, 0, 2);
            x0 = x0 - x2;
            x2 = x1;
            x1 = HD_SHUF(x1, x3, 1, 3, 0, 2);
            x1 = HD_SHUF(x1, x1, 0, 2, 1, 3);
            x2 = HD_SHUF(x2, x3, 0, 2, 1, 3);
            x2 = HD_SHUF(x2, x2, 0, 2, 1, 3);
            x1 = x1 + x2;
            HdSt(e, x1);
            x1 = HdLd(e + -12);
            x2 = x1;
            x0 = HD_SHUF(x0, x0, 2, 1, 3, 0);
            x1 = HD_SHUF(x1, x0, 0, 2, 0, 2);
            x2 = HD_SHUF(x2, x0, 1, 3, 1, 3);
            x0 = x1;
            x1 = x1 - x2;
            x0 = x0 + x2;
            x2 = x1;
            x2 = HD_SHUF(x2, x1, 1, 0, 1, 0);
            x1 = HD_SHUF(x1, x1, 2, 3, 2, 3);
            x2 = x2 * x5;
            x2 = x2 + x1;
            HdSt(e + -12, x2);
            x1 = x0;
            x1 = HD_SHUF(x1, x0, 0, 1, 0, 1);
            x1 = x1 * x4;
            x0 = HD_SHUF(x0, x0, 2, 3, 2, 3);
            x1 = x1 + x0;
            HdSt(e + -8, x1);
            x0 = HdLd(e + -4);
            x1 = HdLd(e);
            x2 = x0;
            x2 = HD_SHUF(x2, x1, 1, 3, 1, 3);
            x0 = HD_SHUF(x0, x1, 0, 2, 0, 2);
            x1 = x0;
            x1 = x1 - x2;
            x0 = x0 + x2;
            x2 = x1;
            x2 = HD_SHUF(x2, x1, 1, 0, 1, 0);
            x1 = HD_SHUF(x1, x1, 2, 3, 2, 3);
            x2 = x2 * x5;
            x2 = x2 + x1;
            x1 = x0;
            x1 = HD_SHUF(x1, x0, 0, 1, 0, 1);
            x1 = x1 * x4;
            x0 = HD_SHUF(x0, x0, 2, 3, 2, 3);
            x1 = x1 + x0;
            HdSt(e, x1);
            HdSt(e + -4, x2);
            x0 = HdLd(e + 12);
            x2 = HdLd(e + 4);
            x1 = x0;
            x1 = HD_SHUF(x1, x2, 0, 2, 1, 3);
            x0 = HD_SHUF(x0, x2, 1, 3, 0, 2);
            x2 = x0;
            x0 = x1;
            x0 = x0 - x2;
            x1 = HD_SHUF(x1, x1, 0, 2, 1, 3);
            x2 = HD_SHUF(x2, x2, 0, 2, 1, 3);
            x2 = x2 + x1;
            x1 = x0;
            x1 = HD_SHUF(x1, x0, 1, 3, 1, 2);
            x1 = x1 * x6;
            x0 = HD_SHUF(x0, x0, 0, 2, 0, 3);
            HdSt(e + 12, x2);
            x1 = x1 + x0;
            x3 = HdLd(e + 8);
            x1 = x1 * x7;
            HdSt(e + 4, x1);
            x1 = HdLd(e + 16);
            x2 = x3;
            x2 = HD_SHUF(x2, x1, 1, 2, 1, 3);
            x0 = x3;
            x0 = HD_SHUF(x0, x1, 0, 3, 0, 2);
            x0 = x0 - x2;
            x2 = x1;
            x1 = HD_SHUF(x1, x3, 1, 3, 0, 2);
            x1 = HD_SHUF(x1, x1, 0, 2, 1, 3);
            x2 = HD_SHUF(x2, x3, 0, 2, 1, 3);
            x2 = HD_SHUF(x2, x2, 0, 2, 1, 3);
            x1 = x1 + x2;
            HdSt(e + 16, x1);
            x1 = HdLd(e + 4);
            x2 = x1;
            x0 = HD_SHUF(x0, x0, 2, 1, 3, 0);
            x1 = HD_SHUF(x1, x0, 0, 2, 0, 2);
            x2 = HD_SHUF(x2, x0, 1, 3, 1, 3);
            x0 = x1;
            x1 = x1 - x2;
            x0 = x0 + x2;
            x2 = x1;
            x2 = HD_SHUF(x2, x1, 1, 0, 1, 0);
            x1 = HD_SHUF(x1, x1, 2, 3, 2, 3);
            x2 = x2 * x5;
            x2 = x2 + x1;
            HdSt(e + 4, x2);
            x1 = x0;
            x1 = HD_SHUF(x1, x0, 0, 1, 0, 1);
            x1 = x1 * x4;
            x0 = HD_SHUF(x0, x0, 2, 3, 2, 3);
            x1 = x1 + x0;
            HdSt(e + 8, x1);
            x0 = HdLd(e + 12);
            x1 = HdLd(e + 16);
            x2 = x0;
            x2 = HD_SHUF(x2, x1, 1, 3, 1, 3);
            x0 = HD_SHUF(x0, x1, 0, 2, 0, 2);
            x1 = x0;
            x1 = x1 - x2;
            x0 = x0 + x2;
            x2 = x1;
            x2 = HD_SHUF(x2, x1, 1, 0, 1, 0);
            x1 = HD_SHUF(x1, x1, 2, 3, 2, 3);
            x2 = x2 * x5;
            x2 = x2 + x1;
            x1 = x0;
            x1 = HD_SHUF(x1, x0, 0, 1, 0, 1);
            x1 = x1 * x4;
            x0 = HD_SHUF(x0, x0, 2, 3, 2, 3);
            x1 = x1 + x0;
            HdSt(e + 12, x2);
            HdSt(e + 16, x1);
            e += 32;
        }
    }
    HdBitRev(d, n, s);
    float* const end = d + h;
    const float hf = 0.5f;
    const float* tp = sz >= 4 ? tab + (sz >> 1) : tab2;
    const float* const tend = tp + 1024;
    float* c = d;
    e = end;
    do {
        float f3 = c[0], f1 = tp[1], f2 = tp[0], f4 = c[1];
        e -= 2;
        float f6 = e[1] - f4;
        f4 = f4 + e[1];
        float f7 = f1, f5 = f3 + e[0];
        f3 = f3 - e[0];
        f7 = f7 * f5; f1 = f1 * f6;
        float o2 = f2;
        f2 = f2 * f6; f6 = o2 * f5;
        f2 = f2 + f7; f2 = f2 * hf; f4 = f4 * hf;
        f1 = f1 - f6;
        f5 = f2 + f4; c[0] = f5;
        f1 = f1 * hf; f3 = f3 * hf;
        f5 = f1 + f3; c[1] = f5;
        tp += sz; c += 2;
        f4 = f4 - f2; f1 = f1 - f3;
        e[0] = f4; e[1] = f1;
    } while ((uintptr_t)tp < (uintptr_t)tend);
    do {
        float f3 = c[0], f4 = c[1];
        e -= 2;
        float f6 = e[1] - f4;
        f4 = f4 + e[1];
        tp -= sz;
        float f2 = tp[1], f1 = tp[0];
        float f7 = f1, f5 = f3 + e[0];
        f3 = f3 - e[0];
        f7 = f7 * f5; f1 = f1 * f6;
        float o2 = f2;
        f2 = f2 * f6; f6 = o2 * f5;
        f2 = f2 + f7; f2 = f2 * hf; f4 = f4 * hf;
        f1 = f1 - f6;
        f5 = f2 + f4; c[0] = f5;
        f1 = f1 * hf; f3 = f3 * hf;
        f5 = f1 + f3; c[1] = f5;
        c += 2;
        f4 = f4 - f2; f1 = f1 - f3;
        e[0] = f4; e[1] = f1;
    } while ((uintptr_t)c < (uintptr_t)e);
    const int32_t q4 = sz >> 2;
    if (q4 > 1) {
        const float* tw = q4 >= 4 ? tab + (q4 >> 1) : tab2;
        for (float* v = d; (uintptr_t)v < (uintptr_t)end; v += 2, tw += q4) {
            float f0 = tw[0], f2 = tw[1], f3 = v[0], f1 = -v[1];
            float f5 = f2 * f1, f6 = f0 * f3;
            f0 = f0 * f1; f2 = f2 * f3;
            v[0] = f5 + f6; v[1] = f0 - f2;
        }
        return;
    }
    float f6 = tab[0] * hf, f7 = tab[1] * hf;
    const float* tb = tab2;
    const float* u = tab + 2;
    float* ee = d + 2;
    for (;;) {
        float f2 = tb[0], f3 = tb[1], f1 = -ee[-1], f4 = ee[-2];
        f2 = f2 * hf;
        float f5 = f2 + f6;
        f3 = f3 * hf;
        f6 = f3 + f7;
        float slot = f6;
        f7 = f1 * f6;
        f1 = f1 * f5;
        float o4 = f4;
        f4 = f4 * slot;
        f6 = o4 * f5;
        f7 = f7 + f6;
        ee[-2] = f7;
        f1 = f1 - f4;
        f4 = ee[0];
        ee[-1] = f1;
        f6 = u[0]; f5 = u[1];
        f1 = -ee[1];
        f5 = f5 * hf;
        f3 = f3 + f5;
        slot = f5;
        f6 = f6 * hf;
        f2 = f2 + f6;
        f7 = f2; f5 = f3;
        f5 = f5 * f1; f7 = f7 * f4;
        f2 = f2 * f1; f3 = f3 * f4;
        f5 = f5 + f7; f2 = f2 - f3;
        ee[0] = f5; ee[1] = f2;
        ee += 4; tb += 2; u += 2;
        f7 = slot;
        if (!((uintptr_t)(ee - 2) < (uintptr_t)end)) break;
    }
}

// f_011035c0 (usercall: eax = coef[5], edi = state[4 per channel]; stack: obj, count): per channel a 4-state scalar
// recursive filter run in place over obj's buffer (u32 buf at +0, u16 stride at +0xc, u16 length at +0xe). f6/f7 =
// coef[0..1] stay in registers in the original, k2..k4 are its stack copies of coef[2..4].
static inline void HdChain(const float* cf, float* st, const uint8_t* obj, uint32_t count) {
    const float f6 = cf[0], f7 = cf[1], k2 = cf[2], k3 = cf[3], k4 = cf[4];
    for (uint32_t ch = 0; ch < count; ++ch, st += 4) {
        float* v = HD_PTR(*(const uint32_t*)obj) + (uint32_t)*(const uint16_t*)(obj + 0xc) * ch;
        const uint32_t m = *(const uint16_t*)(obj + 0xe);
        float f0, f4, f3 = st[0], f2 = st[1], f1 = st[2], f5 = st[3];
        uint32_t i = 0;
        if (m >= 4) do {
            f2 = f2 * k2;
            f0 = v[0];
            f4 = f0;
            f4 = f4 * f6;
            f2 = f2 + f4;
            f4 = f3;
            f3 = f3 * k2;
            f4 = f4 * f7;
            f4 = f4 + f2;
            f2 = f5;
            f2 = f2 * k4;
            f2 = f2 + f4;
            f4 = f1;
            f1 = f1 * k3;
            f4 = f4 * k4;
            f1 = f1 + f2;
            f2 = v[1];
            f5 = f2;
            f5 = f5 * f6;
            f3 = f3 + f5;
            f5 = f0;
            f5 = f5 * k2;
            v[0] = f1;
            f0 = f0 * f7;
            f0 = f0 + f3;
            f4 = f4 + f0;
            f3 = f1;
            f1 = f1 * k3;
            f3 = f3 * k4;
            f1 = f1 + f4;
            f0 = f1;
            v[1] = f1;
            f1 = v[2];
            f4 = f1;
            f4 = f4 * f6;
            f5 = f5 + f4;
            f4 = f2;
            f4 = f4 * k2;
            f2 = f2 * f7;
            f2 = f2 + f5;
            f5 = f0;
            f0 = f0 * k3;
            f5 = f5 * k4;
            f3 = f3 + f2;
            f0 = f0 + f3;
            f3 = v[3];
            f2 = f3;
            f2 = f2 * f6;
            f4 = f4 + f2;
            f2 = f1;
            f1 = f1 * f7;
            f1 = f1 + f4;
            f1 = f1 + f5;
            v[2] = f0;
            f5 = f0;
            f0 = f0 * k3;
            f0 = f0 + f1;
            v[3] = f0;
            f1 = f0;
            v += 4; i += 4;
        } while (i + 3 < m);
        if (i < m) do {
            f4 = v[0];
            f4 = f4 * f6;
            f0 = f2;
            f0 = f0 * k2;
            f0 = f0 + f4;
            f4 = f3;
            f4 = f4 * f7;
            f4 = f4 + f0;
            f0 = f5;
            f0 = f0 * k4;
            f5 = f1;
            f1 = f1 * k3;
            f2 = f3;
            f3 = v[0];
            f0 = f0 + f4;
            f1 = f1 + f0;
            v[0] = f1;
            ++v; ++i;
        } while (i < m);
        st[0] = f3; st[1] = f2; st[2] = f1; st[3] = f5;
    }
}

// f_010c2360 (thiscall, stdcall args buf, n, idx): biquad, direct form I, in place. k = b0 b1 b2 a1 a2 (this+0x80),
// s = state {x1, x2, y1, y2}.
static inline void HdBiquad(const float* k, float* s, float* p, uint32_t n) {
    float x1 = s[0], x2 = s[1], y1 = s[2], y2 = s[3];
    for (uint32_t i = 0; i < n; ++i) {
        const float x = p[i];
        const float y = k[3] * y1 + (k[4] * y2 + (k[1] * x1 + (x * k[0] + k[2] * x2)));
        x2 = x1; x1 = x; y2 = y1; y1 = y; p[i] = y;
    }
    s[0] = x1; s[1] = x2; s[2] = y1; s[3] = y2;
}

// f_010c28e0 (same args): the same filter four samples at a time with the 8 x 4 matrix at this+0 (rows m[0..7]); the
// scalar one runs up to a 16-byte boundary of the guest address pva and over the last n % 4 samples.
static inline void HdBiquadBlock(const float* obj, float* s, float* p, uint32_t pva, uint32_t n) {
    if (pva & 15) {
        uint32_t h = (16 - (pva & 15)) >> 2;
        if (h >= n) h = n;
        HdBiquad(obj + 32, s, p, h);
        p += h; n -= h;
    }
    HdV4 m[8];
    for (int r = 0; r < 8; ++r) m[r] = HdLd(obj + 4 * r);
    HdV4 s0 = HdBc(s[0]), s1 = HdBc(s[1]), s2 = HdBc(s[2]), s3 = HdBc(s[3]);
    const uint32_t body = n & ~3u;
    for (uint32_t i = 0; i < body; i += 4) {
        const HdV4 x = HdLd(p + i);
        HdV4 a = (m[7] * s3 + m[6] * s2) + m[1] * HdBc(x[2]);
        a = a + (m[0] * x + (m[5] * s1 + m[4] * s0));
        const HdV4 y = a + (HdBc(x[0]) * m[3] + HdBc(x[1]) * m[2]);
        HdSt(p + i, y);
        s0 = HdBc(x[3]); s1 = HdBc(x[2]); s2 = HdBc(y[3]); s3 = HdBc(y[2]);
    }
    s[0] = s0[0]; s[1] = s1[0]; s[2] = s2[0]; s[3] = s3[0];
    if (n - body) HdBiquad(obj + 32, s, p + body, n - body);
}
#endif
