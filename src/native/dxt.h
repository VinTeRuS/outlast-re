// DXT1/3/5 -> BGRA8 (memory order B, G, R, A) block decoders. Header only so tools/difftest/dxt_test.cpp can check the
// fast one against the reference without the rest of the host. `mode` is 1 (DXT1), 3 (DXT2/3) or 5 (DXT4/5).
#pragma once
#include <cstdint>
#include <cstring>
#if defined(__ARM_NEON)
#include <arm_neon.h>
#elif defined(__x86_64__) || defined(__i386__)
#include <immintrin.h>
#endif

namespace dxt {

// ---- reference: straight from the spec, one pixel at a time ----
inline void Rgb565(uint16_t c, uint8_t out[4]) {
    out[2] = uint8_t(((c >> 11) & 31) * 255 / 31);
    out[1] = uint8_t(((c >> 5) & 63) * 255 / 63);
    out[0] = uint8_t((c & 31) * 255 / 31);
    out[3] = 255;
}

inline void RefColorBlock(const uint8_t* b, bool dxt1, uint8_t px[16][4]) {
    uint16_t c0 = uint16_t(b[0] | b[1] << 8), c1 = uint16_t(b[2] | b[3] << 8);
    uint8_t pal[4][4];
    Rgb565(c0, pal[0]);
    Rgb565(c1, pal[1]);
    if (c0 > c1 || !dxt1) {
        for (int k = 0; k < 4; ++k) {
            pal[2][k] = uint8_t((2 * pal[0][k] + pal[1][k] + 1) / 3);
            pal[3][k] = uint8_t((pal[0][k] + 2 * pal[1][k] + 1) / 3);
        }
    } else {
        for (int k = 0; k < 4; ++k) pal[2][k] = uint8_t((pal[0][k] + pal[1][k]) / 2);
        pal[3][0] = pal[3][1] = pal[3][2] = pal[3][3] = 0;  // transparent black
    }
    uint32_t idx = uint32_t(b[4] | b[5] << 8 | b[6] << 16 | uint32_t(b[7]) << 24);
    for (int i = 0; i < 16; ++i) memcpy(px[i], pal[(idx >> (2 * i)) & 3], 4);
}

inline void RefBlock(int mode, const uint8_t* b, uint8_t px[16][4]) {
    if (mode == 1) {
        RefColorBlock(b, true, px);
    } else if (mode == 3) {
        RefColorBlock(b + 8, false, px);
        for (int i = 0; i < 16; ++i) px[i][3] = uint8_t(((b[i / 2] >> (4 * (i & 1))) & 15) * 17);
    } else {
        RefColorBlock(b + 8, false, px);
        uint8_t a[8] = {b[0], b[1]};
        if (a[0] > a[1]) {
            for (int i = 1; i < 7; ++i) a[i + 1] = uint8_t(((7 - i) * a[0] + i * a[1] + 3) / 7);
        } else {
            for (int i = 1; i < 5; ++i) a[i + 1] = uint8_t(((5 - i) * a[0] + i * a[1] + 2) / 5);
            a[6] = 0;
            a[7] = 255;
        }
        uint64_t bits = 0;
        for (int i = 0; i < 6; ++i) bits |= uint64_t(b[2 + i]) << (8 * i);
        for (int i = 0; i < 16; ++i) px[i][3] = a[(bits >> (3 * i)) & 7];
    }
}

// `rows` block rows of `pitch` bytes -> w x h pixels; packed16 writes A1R5G5B5 instead (DXT1 on 16-bit hosts).
inline void DecodeRef(int mode, const uint8_t* src, unsigned pitch, unsigned w, unsigned h, uint8_t* dst, int dst_pitch,
                      bool packed16) {
    unsigned bw = (w + 3) / 4, bh = (h + 3) / 4, bytes = mode == 1 ? 8 : 16;
    uint8_t px[16][4];
    for (unsigned by = 0; by < bh; ++by) {
        for (unsigned bx = 0; bx < bw; ++bx) {
            RefBlock(mode, src + by * pitch + bx * bytes, px);
            for (unsigned y = 0; y < 4 && by * 4 + y < h; ++y) {
                for (unsigned x = 0; x < 4 && bx * 4 + x < w; ++x) {
                    const uint8_t* p = px[y * 4 + x];
                    if (packed16) {  // B, G, R, A -> A1R5G5B5
                        uint16_t v = uint16_t((p[3] >= 128 ? 0x8000 : 0) | (p[2] >> 3) << 10 | (p[1] >> 3) << 5 | (p[0] >> 3));
                        memcpy(dst + int(by * 4 + y) * dst_pitch + (bx * 4 + x) * 2, &v, 2);
                    } else {
                        memcpy(dst + int(by * 4 + y) * dst_pitch + (bx * 4 + x) * 4, p, 4);
                    }
                }
            }
        }
    }
}

// ---- fast: per-block 4-entry palette of packed pixels, whole rows stored at once, no intermediate pixel array ----
struct Tables {
    uint8_t c5[32], c6[64];
    uint8_t shuf[256][16];  // 4 two-bit indices -> byte shuffle that picks the 4 palette pixels
    Tables() {
        for (int v = 0; v < 256; ++v)
            for (int x = 0; x < 4; ++x)
                for (int k = 0; k < 4; ++k) shuf[v][x * 4 + k] = uint8_t(((v >> (2 * x)) & 3) * 4 + k);
        for (int i = 0; i < 32; ++i) c5[i] = uint8_t(i * 255 / 31);
        for (int i = 0; i < 64; ++i) c6[i] = uint8_t(i * 255 / 63);
    }
};
inline const Tables& T() {
    static const Tables t;
    return t;
}

inline void Palette(const Tables& t, const uint8_t* b, bool dxt1, uint32_t pal[4]) {
    unsigned c0 = b[0] | b[1] << 8, c1 = b[2] | b[3] << 8;
    unsigned r0 = t.c5[c0 >> 11], g0 = t.c6[(c0 >> 5) & 63], b0 = t.c5[c0 & 31];
    unsigned r1 = t.c5[c1 >> 11], g1 = t.c6[(c1 >> 5) & 63], b1 = t.c5[c1 & 31];
    pal[0] = 0xFF000000u | r0 << 16 | g0 << 8 | b0;
    pal[1] = 0xFF000000u | r1 << 16 | g1 << 8 | b1;
    if (c0 > c1 || !dxt1) {
        pal[2] = 0xFF000000u | ((2 * r0 + r1 + 1) / 3) << 16 | ((2 * g0 + g1 + 1) / 3) << 8 | ((2 * b0 + b1 + 1) / 3);
        pal[3] = 0xFF000000u | ((r0 + 2 * r1 + 1) / 3) << 16 | ((g0 + 2 * g1 + 1) / 3) << 8 | ((b0 + 2 * b1 + 1) / 3);
    } else {
        pal[2] = 0xFF000000u | ((r0 + r1) / 2) << 16 | ((g0 + g1) / 2) << 8 | ((b0 + b1) / 2);
        pal[3] = 0;
    }
}

// 16 pixels of a block from its palette and the 4 index bytes. One byte shuffle per row of 4 pixels (NEON tbl /
// SSSE3 pshufb); other targets fall back to scalar lookups.
#if defined(__ARM_NEON)
#define DXT_FAST_ATTR
inline void Pixels(const Tables& t, const uint32_t pal[4], const uint8_t* ib, uint32_t p[16]) {
    const uint8x16_t pv = vreinterpretq_u8_u32(vld1q_u32(pal));
    for (int y = 0; y < 4; ++y) vst1q_u8(reinterpret_cast<uint8_t*>(p + y * 4), vqtbl1q_u8(pv, vld1q_u8(t.shuf[ib[y]])));
}
#elif defined(__x86_64__) || defined(__i386__)
#define DXT_FAST_ATTR __attribute__((target("ssse3")))  // every x86 CPU of the last 15 years
DXT_FAST_ATTR inline void Pixels(const Tables& t, const uint32_t pal[4], const uint8_t* ib, uint32_t p[16]) {
    const __m128i pv = _mm_loadu_si128(reinterpret_cast<const __m128i*>(pal));
    for (int y = 0; y < 4; ++y)
        _mm_storeu_si128(reinterpret_cast<__m128i*>(p + y * 4),
                         _mm_shuffle_epi8(pv, _mm_loadu_si128(reinterpret_cast<const __m128i*>(t.shuf[ib[y]]))));
}
#else
#define DXT_FAST_ATTR
inline void Pixels(const Tables&, const uint32_t pal[4], const uint8_t* ib, uint32_t p[16]) {
    for (int y = 0; y < 4; ++y)
        for (int x = 0; x < 4; ++x) p[y * 4 + x] = pal[(ib[y] >> (2 * x)) & 3];
}
#endif

// Block rows [by0, by1) of a decode into 32-bit pixels; rows of blocks are independent, so callers may split them.
DXT_FAST_ATTR inline void DecodeRows(int mode, const uint8_t* src, unsigned pitch, unsigned w, unsigned h, uint8_t* dst, int dst_pitch,
                       unsigned by0, unsigned by1) {
    const Tables& t = T();
    const unsigned bw = (w + 3) / 4, bytes = mode == 1 ? 8 : 16;
    for (unsigned by = by0; by < by1; ++by) {
        const uint8_t* s = src + by * pitch;
        const unsigned rows = h - by * 4 < 4 ? h - by * 4 : 4;
        for (unsigned bx = 0; bx < bw; ++bx, s += bytes) {
            uint32_t pal[4], p[16];
            Palette(t, s + (mode == 1 ? 0 : 8), mode == 1, pal);
            const uint8_t* ib = s + (mode == 1 ? 4 : 12);
            Pixels(t, pal, ib, p);
            if (mode == 3) {
                for (int i = 0; i < 16; ++i) p[i] = (p[i] & 0xFFFFFFu) | uint32_t((s[i / 2] >> (4 * (i & 1))) & 15) * 17u << 24;
            } else if (mode == 5) {
                unsigned a[8] = {s[0], s[1]};
                if (a[0] > a[1]) {
                    for (unsigned i = 1; i < 7; ++i) a[i + 1] = ((7 - i) * a[0] + i * a[1] + 3) / 7;
                } else {
                    for (unsigned i = 1; i < 5; ++i) a[i + 1] = ((5 - i) * a[0] + i * a[1] + 2) / 5;
                    a[6] = 0;
                    a[7] = 255;
                }
                uint64_t bits;
                memcpy(&bits, s + 2, 6);  // little endian: only the low 48 bits are used below
                for (int i = 0; i < 16; ++i) p[i] = (p[i] & 0xFFFFFFu) | a[(bits >> (3 * i)) & 7] << 24;
            }
            uint8_t* d = dst + int(by * 4) * dst_pitch + bx * 16;
            if (bx * 4 + 4 <= w) {
                for (unsigned y = 0; y < rows; ++y, d += dst_pitch) memcpy(d, p + y * 4, 16);
            } else {
                for (unsigned y = 0; y < rows; ++y, d += dst_pitch) memcpy(d, p + y * 4, (w - bx * 4) * 4);
            }
        }
    }
}

DXT_FAST_ATTR inline void Decode(int mode, const uint8_t* src, unsigned pitch, unsigned w, unsigned h, uint8_t* dst, int dst_pitch) {
    DecodeRows(mode, src, pitch, w, h, dst, dst_pitch, 0, (h + 3) / 4);
}

}  // namespace dxt
