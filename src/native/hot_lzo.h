// LZO1X decompression (lzo1x_decompress_safe semantics), written from the LZO1X stream format: hot_lzo.cpp, and
// tests/lzo_test.cpp against the system liblzo2.
#pragma once
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace hot_lzo {
enum { kOk = 0, kError = -1, kInputOverrun = -4, kOutputOverrun = -5, kLookbehindOverrun = -6, kInputNotConsumed = -8 };

// lzo1x_decompress_safe: in/in_len -> out, *out_len = capacity in, bytes written out. Returns kOk or an error.
inline int Lzo1xDecompressSafe(const uint8_t* in, size_t in_len, uint8_t* out, size_t* out_len) {
    const uint8_t* ip = in;
    const uint8_t* const ip_end = in + in_len;
    uint8_t* op = out;
    uint8_t* const op_end = out + *out_len;
    const uint8_t* m;
    size_t t;
    auto fail = [&](int e) { *out_len = size_t(op - out); return e; };
#define NEED_IP(n) do { if (size_t(ip_end - ip) < size_t(n)) return fail(kInputOverrun); } while (0)
#define NEED_OP(n) do { if (size_t(op_end - op) < size_t(n)) return fail(kOutputOverrun); } while (0)
#define LONG_LEN(base) do { while (true) { NEED_IP(1); if (*ip) break; t += 255; ++ip; } t += (base) + *ip++; } while (0)

    NEED_IP(1);
    if (*ip > 17) {
        t = *ip++ - 17u;
        if (t < 4) goto match_next;
        NEED_OP(t); NEED_IP(t + 1);
        memcpy(op, ip, t); op += t; ip += t;
        goto first_literal_run;
    }
    for (;;) {
        NEED_IP(1);
        t = *ip++;
        if (t >= 16) goto match;
        if (t == 0) LONG_LEN(15);
        NEED_OP(t + 3); NEED_IP(t + 4);
        memcpy(op, ip, t + 3); op += t + 3; ip += t + 3;
    first_literal_run:
        NEED_IP(1);
        t = *ip++;
        if (t >= 16) goto match;
        NEED_IP(1);
        // Three bytes from 2049..3072 back, right after a literal run.
        m = op - (1 + 0x0800) - (t >> 2) - (size_t(*ip++) << 2);
        if (m < out) return fail(kLookbehindOverrun);
        NEED_OP(3);
        op[0] = m[0]; op[1] = m[1]; op[2] = m[2]; op += 3;
        goto match_done;

        for (;;) {
        match:
            if (t >= 64) {         // M2: 3..8 bytes, up to 2048 back
                NEED_IP(1);
                m = op - 1 - ((t >> 2) & 7) - (size_t(*ip++) << 3);
                t = (t >> 5) - 1;
            } else if (t >= 32) {  // M3: up to 16384 back
                t &= 31;
                if (t == 0) LONG_LEN(31);
                NEED_IP(2);
                m = op - 1 - ((ip[0] >> 2) + (size_t(ip[1]) << 6));
                ip += 2;
            } else if (t >= 16) {  // M4: 16385..49151 back, or the end marker
                m = op - (size_t(t & 8) << 11);
                t &= 7;
                if (t == 0) LONG_LEN(7);
                NEED_IP(2);
                m -= (ip[0] >> 2) + (size_t(ip[1]) << 6);
                ip += 2;
                if (m == op) {
                    *out_len = size_t(op - out);
                    return ip == ip_end ? kOk : ip < ip_end ? kInputNotConsumed : kInputOverrun;
                }
                m -= 0x4000;
            } else {               // M1: two bytes, up to 1024 back
                NEED_IP(1);
                m = op - 1 - (t >> 2) - (size_t(*ip++) << 2);
                if (m < out) return fail(kLookbehindOverrun);
                NEED_OP(2);
                op[0] = m[0]; op[1] = m[1]; op += 2;
                goto match_done;
            }
            if (m < out) return fail(kLookbehindOverrun);
            NEED_OP(t + 2);
            for (size_t i = 0; i < t + 2; ++i) op[i] = m[i];  // may overlap: byte by byte, like the original
            op += t + 2;
        match_done:
            t = ip[-2] & 3u;
            if (t == 0) break;
        match_next:
            NEED_OP(t); NEED_IP(t + 1);
            for (size_t i = 0; i < t; ++i) op[i] = ip[i];
            op += t; ip += t;
            t = *ip++;
        }
    }
#undef NEED_IP
#undef NEED_OP
#undef LONG_LEN
}

}  // namespace hot_lzo
