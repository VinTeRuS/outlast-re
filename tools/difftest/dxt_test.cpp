// Fast DXT decoder vs the reference on random blocks and odd sizes: g++ -O2 -I src/native -o build/difftest/dxt_test tools/difftest/dxt_test.cpp
#include "dxt.h"
#include <cstdio>
#include <cstdlib>
#include <vector>

int main() {
    srand(1);
    long bad = 0, n = 0;
    for (int iter = 0; iter < 20000; ++iter) {
        const int mode = (int[]){1, 3, 5}[iter % 3];
        unsigned w = 1 + rand() % 70, h = 1 + rand() % 70;
        if (iter % 5 == 0) w = h = 4 * (1 + rand() % 40);
        const unsigned bytes = mode == 1 ? 8 : 16, bw = (w + 3) / 4, bh = (h + 3) / 4, pitch = bw * bytes + (iter & 1 ? 8 : 0);
        std::vector<uint8_t> src(pitch * bh);
        for (auto& b : src) b = uint8_t(rand());
        if (iter % 7 == 0) {  // force c0 <= c1 and the a0 <= a1 alpha form often
            for (unsigned i = 0; i < bw * bh; ++i) {
                uint8_t* b = &src[(i / bw) * pitch + (i % bw) * bytes];
                if (rand() & 1) { uint8_t* c = b + (mode == 1 ? 0 : 8); c[2] = c[0] + 1; c[3] = c[1] + (c[0] == 255); }
                if (mode == 5 && (rand() & 1)) b[1] = uint8_t(b[0] + rand() % 4);
            }
        }
        std::vector<uint8_t> a(w * h * 4, 0xAA), b(w * h * 4, 0x55);
        dxt::DecodeRef(mode, src.data(), pitch, w, h, a.data(), int(w * 4), false);
        dxt::Decode(mode, src.data(), pitch, w, h, b.data(), int(w * 4));
        ++n;
        if (a != b) ++bad;
    }
    printf("%ld cases, %ld mismatches\n", n, bad);
    return bad != 0;
}
