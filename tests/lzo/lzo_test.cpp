// hot_lzo.h against the system liblzo2: c++ -O2 -std=c++17 tests/lzo/lzo_test.cpp -Isrc/native -llzo2 && ./a.out
#include "hot_lzo.h"

#include <lzo/lzo1x.h>

#include <cstdio>
#include <random>
#include <vector>

int main() {
    if (lzo_init() != LZO_E_OK) return 2;
    std::mt19937 rng(1);
    std::vector<unsigned char> wrk(LZO1X_999_MEM_COMPRESS);
    int cases = 0, bad = 0;
    for (int it = 0; it < 4000; ++it) {
        const size_t n = rng() % (it < 3000 ? 70000 : 300);
        std::vector<unsigned char> src(n);
        const int kind = it % 4;  // random, runs, text-like, mostly zero
        for (size_t i = 0; i < n; ++i)
            src[i] = kind == 0 ? rng() : kind == 1 ? (i / (1 + rng() % 40)) & 0xff
                   : kind == 2 ? "the quick brown fox "[rng() % 20] : (rng() % 50 ? 0 : rng());
        std::vector<unsigned char> z(n + n / 16 + 64 + 3);
        lzo_uint zn = z.size();
        (it & 1 ? lzo1x_999_compress : lzo1x_1_compress)(src.data(), n, z.data(), &zn, wrk.data());
        // Whole stream, cut streams, short and long output buffers: same code, length and bytes as liblzo2.
        for (int v = 0; v < 4; ++v) {
            const size_t in_len = v == 1 && zn > 1 ? rng() % zn : zn;
            const size_t cap = v == 2 && n ? rng() % n : n + (v == 3 ? 7 : 0);
            std::vector<unsigned char> a(cap + 1), b(cap + 1);
            lzo_uint an = cap;
            size_t bn = cap;
            const int ra = lzo1x_decompress_safe(z.data(), in_len, a.data(), &an, nullptr);
            const int rb = hot_lzo::Lzo1xDecompressSafe(z.data(), in_len, b.data(), &bn);
            ++cases;
            bool ok = ra == rb && (ra != LZO_E_OK || (an == bn && memcmp(a.data(), b.data(), an) == 0));
            if (v == 0 && (ra != LZO_E_OK || an != n || memcmp(a.data(), src.data(), n) != 0)) ok = false;
            if (!ok && bad++ < 10)
                printf("case %d/%d kind %d n %zu in %zu cap %zu: lzo %d/%lu mine %d/%zu\n", it, v, kind, n, in_len, cap,
                       ra, (unsigned long)an, rb, bn);
        }
    }
    printf("%d cases, %d different\n", cases, bad);
    return bad != 0;
}
