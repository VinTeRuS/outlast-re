// DXT1/DXT5 blocks -> ASTC 4x4 blocks, for GPUs without BC formats (Mali, PowerVR): 16 bytes a block instead of the 64
// of decoded pixels. A DXT colour block is two endpoints and 2-bit weights, which ASTC holds as they are; only DXT5
// blocks whose alpha and colour both vary lose precision (4 alpha steps, endpoints on 48 levels).
#pragma once
#include <cstdint>
#include <cstring>

namespace dxt_astc {

struct Bits {  // 128 bits, filled from bit 0 up
    uint64_t v[2] = {0, 0};
    unsigned at = 0;
    void Put(uint32_t x, unsigned n) {
        if (!n) return;
        const unsigned i = at >> 6, s = at & 63;
        v[i] |= uint64_t(x) << s;
        if (s + n > 64) v[i + 1] |= uint64_t(x) >> (64 - s);
        at += n;
    }
};

inline uint64_t Reverse64(uint64_t x) {
    x = (x >> 1 & 0x5555555555555555u) | (x & 0x5555555555555555u) << 1;
    x = (x >> 2 & 0x3333333333333333u) | (x & 0x3333333333333333u) << 2;
    x = (x >> 4 & 0x0f0f0f0f0f0f0f0fu) | (x & 0x0f0f0f0f0f0f0f0fu) << 4;
    return __builtin_bswap64(x);
}

// The 8-bit code of five trits: the ASTC specification gives the decoding, the table is its inverse.
struct TritTable {
    uint8_t code[243];
    TritTable() {
        for (unsigned T = 256; T-- > 0;) {  // the lowest code of a combination wins: a cut-off group has zeros above
            auto bit = [&](unsigned i) { return T >> i & 1; };
            unsigned C, t[5];
            if ((T >> 2 & 7) == 7) {
                C = (T >> 5 & 7) << 2 | (T & 3);
                t[4] = t[3] = 2;
            } else {
                C = T & 31;
                if ((T >> 5 & 3) == 3) t[4] = 2, t[3] = bit(7);
                else t[4] = bit(7), t[3] = T >> 5 & 3;
            }
            if ((C & 3) == 3) t[2] = 2, t[1] = C >> 4 & 1, t[0] = (C >> 3 & 1) << 1 | ((C >> 2 & 1) & ~(C >> 3 & 1));
            else if ((C >> 2 & 3) == 3) t[2] = 2, t[1] = 2, t[0] = C & 3;
            else t[2] = C >> 4 & 1, t[1] = C >> 2 & 3, t[0] = (C >> 1 & 1) << 1 | ((C & 1) & ~(C >> 1 & 1));
            code[t[0] + 3 * t[1] + 9 * t[2] + 27 * t[3] + 81 * t[4]] = uint8_t(T);
        }
    }
};

// n values of `bits` low bits plus a trit each (value = trit << bits | low).
inline void PutTrits(Bits& out, const uint8_t* v, unsigned n, unsigned bits) {
    static const TritTable table;
    static const uint8_t kAt[5] = {0, 2, 4, 5, 7}, kWidth[5] = {2, 2, 1, 2, 1};
    for (unsigned i = 0; i < n; i += 5) {
        unsigned t = 0, mul = 1;
        for (unsigned k = 0; k < 5 && i + k < n; ++k, mul *= 3) t += (v[i + k] >> bits) * mul;
        const unsigned T = table.code[t];
        if (!bits) {  // the weights: the group is its code, cut off after the last value
            const unsigned left = n - i, width = left < 5 ? kAt[left] : 8;
            out.Put(T & ((1u << width) - 1), width);
            continue;
        }
        for (unsigned k = 0; k < 5 && i + k < n; ++k) {
            out.Put(v[i + k] & ((1u << bits) - 1), bits);
            out.Put(T >> kAt[k] & ((1u << kWidth[k]) - 1), kWidth[k]);
        }
    }
}

// Endpoint values on 48 levels (4 bits + trit): the nearest code of each 8-bit value.
struct Range48 {
    uint8_t code[256], value[256];
    Range48() {
        uint8_t un[48];
        for (unsigned c = 0; c < 48; ++c) {  // the specification's bit formula: A = aaaaaaaaa, B = dcb000dcb, C = 22 for "dcba"
            const unsigned a = c & 1, dcb = c >> 1 & 7, D = c >> 4;
            unsigned T = D * 22 + (dcb << 6 | dcb);
            const unsigned A = a ? 0x1ff : 0;
            T ^= A;
            un[c] = uint8_t((A & 0x80) | T >> 2);
        }
        for (int x = 0; x < 256; ++x) {
            int best = 0;
            for (int c = 1; c < 48; ++c)
                if ((un[c] - x) * (un[c] - x) < (un[best] - x) * (un[best] - x)) best = c;
            code[x] = uint8_t(best);
            value[x] = un[best];
        }
    }
};
inline const Range48& R48() { static const Range48 r; return r; }

inline void Finish(const Bits& low, const Bits& weights, uint8_t* out) {
    const uint64_t v[2] = {low.v[0] | Reverse64(weights.v[1]), low.v[1] | Reverse64(weights.v[0])};
    memcpy(out, v, 16);
}

// Alpha of a DXT5 block and its real range; a range of kFlat or less is held as one value, a wider one in four steps.
constexpr int kFlat = 2;
inline void Alpha(const uint8_t* b, uint8_t alpha[16], uint8_t* amin, uint8_t* amax) {
    const int a0 = b[0], a1 = b[1];
    uint8_t pal[8] = {b[0], b[1]};
    if (a0 > a1) {
        for (int i = 1; i < 7; ++i) pal[i + 1] = uint8_t(((7 - i) * a0 + i * a1 + 3) / 7);
    } else {
        for (int i = 1; i < 5; ++i) pal[i + 1] = uint8_t(((5 - i) * a0 + i * a1 + 2) / 5);
        pal[6] = 0, pal[7] = 255;
    }
    uint64_t bits;
    memcpy(&bits, b, 8);
    bits >>= 16;
    *amin = 255, *amax = 0;
    for (int i = 0; i < 16; ++i) {
        alpha[i] = pal[bits >> (3 * i) & 7];
        if (alpha[i] < *amin) *amin = alpha[i];
        if (alpha[i] > *amax) *amax = alpha[i];
    }
}
inline uint8_t AlphaStep(int a, int amin, int span) { return uint8_t(((a - amin) * 6 + span) / (2 * span)); }  // round(3 x)

// Mean square error the four steps bring to the alpha of `n` DXT5 blocks.
inline double AlphaError(const uint8_t* b, uint32_t n) {
    uint64_t sum = 0;
    for (uint32_t k = 0; k < n; ++k, b += 16) {
        uint8_t a[16], lo, hi;
        Alpha(b, a, &lo, &hi);
        const int span = hi - lo;
        if (span <= kFlat) continue;
        for (int i = 0; i < 16; ++i) {
            const int e = a[i] - lo - AlphaStep(a[i], lo, span) * span / 3;
            sum += uint32_t(e * e);
        }
    }
    return n ? double(sum) / (16.0 * n) : 0;
}

// kind 1 (DXT1) or 5 (DXT5): one block at `b` -> 16 bytes at `out`.
template <int kind>
inline void Block(const uint8_t* b, uint8_t* out) {
    const uint8_t* c = kind == 1 ? b : b + 8;
    const uint32_t c0 = uint32_t(c[0] | c[1] << 8), c1 = uint32_t(c[2] | c[3] << 8);
    uint32_t idx;
    memcpy(&idx, c + 4, 4);
    // Nearly every DXT1 block (four colours, or one colour), put together directly: the same bits as the general path
    // below, about twice as fast, so that streaming is no slower than decoding.
    if (kind == 1 && (c0 > c1 || (c0 == c1 && !(idx & idx >> 1 & 0x55555555u)))) {
        uint64_t r0 = c0 >> 11, g0 = c0 >> 5 & 63, b0 = c0 & 31, r1 = c1 >> 11, g1 = c1 >> 5 & 63, b1 = c1 & 31;
        r0 = r0 << 3 | r0 >> 2, g0 = g0 << 2 | g0 >> 4, b0 = b0 << 3 | b0 >> 2;
        r1 = r1 << 3 | r1 >> 2, g1 = g1 << 2 | g1 >> 4, b1 = b1 << 3 | b1 >> 2;
        const uint32_t hi = idx >> 1 & 0x55555555u, lo = idx & 0x55555555u;
        uint32_t x = c0 == c1 ? 0 : (lo & ~hi) * 3 | (hi & ~lo) | (hi & lo) << 1;
        if (r1 + g1 + b1 < r0 + g0 + b0) {
            uint64_t t = r0; r0 = r1, r1 = t, t = g0, g0 = g1, g1 = t, t = b0, b0 = b1, b1 = t;
            x = ~x;
        }
#ifdef __clang__
        const uint64_t w = __builtin_bitreverse32(x);
#else
        const uint64_t w = Reverse64(x) >> 32;
#endif
        const uint64_t v[2] = {0x42 | 8u << 13 | r0 << 17 | r1 << 25 | g0 << 33 | g1 << 41 | b0 << 49 | b1 << 57,
                               b1 >> 7 | w << 32};
        memcpy(out, v, 16);
        return;
    }
    uint8_t e0[4], e1[4];
    auto expand = [](uint32_t v, uint8_t e[4]) {
        const uint32_t r = v >> 11, g = v >> 5 & 63, l = v & 31;
        e[0] = uint8_t(r << 3 | r >> 2), e[1] = uint8_t(g << 2 | g >> 4), e[2] = uint8_t(l << 3 | l >> 2), e[3] = 255;
    };
    expand(c0, e0);
    expand(c1, e1);
    const bool three = kind == 1 && c0 <= c1;
    const bool holes = three && (idx & idx >> 1 & 0x55555555u);

    uint8_t alpha[16], amin = 255, amax = 255;
    if (kind == 5) Alpha(b, alpha, &amin, &amax);
    const bool vary = kind == 5 && amax - amin > kFlat;
    if (kind == 5 && !vary) e0[3] = e1[3] = uint8_t((amin + amax + 1) / 2);

    // A first endpoint brighter than the second means another encoding to ASTC: swapped, weights inverted.
    const bool swap = !vary && !holes ? e1[0] + e1[1] + e1[2] < e0[0] + e0[1] + e0[2] : false;
    Bits low, w;
    if (!vary && !holes) {
        const uint8_t *p = swap ? e1 : e0, *q = swap ? e0 : e1;
        const bool rgb = p[3] == 255;
        low.Put(three ? 0x51 : 0x42, 11);  // 4x4 weights on 3 / 4 levels
        low.Put(0, 2);
        low.Put(rgb ? 8 : 12, 4);
        for (int i = 0; i < (rgb ? 3 : 4); ++i) low.Put(p[i], 8), low.Put(q[i], 8);
        if (three) {
            uint8_t t[16];
            for (int i = 0; i < 16; ++i) {
                const uint32_t k = idx >> (2 * i) & 3;
                t[i] = k == 2 ? 1 : (k == 1) != swap ? 2 : 0;
            }
            PutTrits(w, t, 16, 0);
        } else {
            // DXT order 0, 1, 1/3, 2/3 -> 0, 3, 1, 2
            const uint32_t hi = idx >> 1 & 0x55555555u, lo = idx & 0x55555555u;
            uint32_t x = (lo & ~hi) * 3 | (hi & ~lo) | (hi & lo) << 1;
            if (swap) x = ~x;
            w.Put(x, 32);
        }
        Finish(low, w, out);
        return;
    }

    // Two weight planes: colour and alpha apart.
    uint8_t ca[16];
    if (holes) {
        // DXT1 with transparent texels: weights on 3 levels, 7-bit endpoints. The colour under a hole is the darker end.
        for (int i = 0; i < 3; ++i) e0[i] = uint8_t((e0[i] & 0xfe) | e0[i] >> 7), e1[i] = uint8_t((e1[i] & 0xfe) | e1[i] >> 7);  // as the GPU will compare them
        const bool dark1 = e1[0] + e1[1] + e1[2] < e0[0] + e0[1] + e0[2];
        const uint8_t *p = dark1 ? e1 : e0, *q = dark1 ? e0 : e1;
        low.Put(0x451, 11);
        low.Put(0, 2);
        low.Put(12, 4);
        for (int i = 0; i < 3; ++i) low.Put(p[i] >> 1, 7), low.Put(q[i] >> 1, 7);
        low.Put(0, 7), low.Put(127, 7);
        uint8_t t[32];
        for (int i = 0; i < 16; ++i) {
            const uint32_t k = idx >> (2 * i) & 3;
            t[2 * i] = k == 3 ? 0 : k == 2 ? 1 : (k == 1) != dark1 ? 2 : 0;
            t[2 * i + 1] = k == 3 ? 0 : 2;
        }
        PutTrits(w, t, 32, 0);
        low.at = 128 - 52 - 2;
        low.Put(3, 2);
        Finish(low, w, out);
        return;
    }
    const Range48& r = R48();
    const uint8_t *p = e0, *q = e1;
    int sp = r.value[p[0]] + r.value[p[1]] + r.value[p[2]], sq = r.value[q[0]] + r.value[q[1]] + r.value[q[2]];
    const bool flip = sq < sp;
    if (flip) { const uint8_t* s = p; p = q; q = s; }
    const int span = amax - amin;
    for (int i = 0; i < 16; ++i) ca[i] = AlphaStep(alpha[i], amin, span);
    low.Put(0x442, 11);
    low.Put(0, 2);
    low.Put(12, 4);
    const uint8_t v[8] = {r.code[p[0]], r.code[q[0]], r.code[p[1]], r.code[q[1]], r.code[p[2]], r.code[q[2]], r.code[amin], r.code[amax]};
    PutTrits(low, v, 8, 4);
    static const uint8_t kOrder[4] = {0, 3, 1, 2};
    for (int i = 0; i < 16; ++i) {
        uint32_t k = kOrder[idx >> (2 * i) & 3];
        if (flip) k = 3 - k;
        w.Put(k | uint32_t(ca[i]) << 2, 4);
    }
    low.at = 128 - 64 - 2;
    low.Put(3, 2);
    Finish(low, w, out);
}

// Block rows of a w x h region; `pitch` and `dst_pitch` are bytes per row of blocks.
template <int kind>
void Rows(const uint8_t* src, unsigned pitch, unsigned w, unsigned h, uint8_t* dst, int dst_pitch) {
    for (unsigned y = 0; y < (h + 3) / 4; ++y)
        for (unsigned x = 0; x < (w + 3) / 4; ++x) Block<kind>(src + y * pitch + x * (kind == 1 ? 8 : 16), dst + int(y) * dst_pitch + x * 16);
}

}  // namespace dxt_astc
