// Native LZO1X decompression for UE3's package/texture streaming (OLGame.exe 0x1123b20 = lzo1x_decompress_safe of
// LZO 2.02, called by appDecompressMemory at 0x496870): the hottest guest function on a phone (2.5% of all CPU).
// Written from the LZO1X stream format. NATIVE_OVERRIDES in tools/recomp/game.py.
//
// Shadow difftest: the first kShadowCalls calls also run the recompiled original (fr_01123b20) into a scratch copy and
// compare result, output length and bytes; any difference logs it and switches the native version off.
#include "win.h"

#include "hot_lzo.h"

#include <atomic>
#include <cstring>
#include <vector>

using namespace native;

extern "C" void fr_01123b20(Ctx* c);

namespace {
constexpr int kShadowCalls = 300;
std::atomic<int> g_shadow_left{kShadowCalls};
std::atomic<bool> g_native_ok{true};
}  // namespace

// cdecl (in, in_len, out, &out_len, wrkmem) -> LZO error code; the caller only tests for 0.
extern "C" void Native_01123b20(Ctx* c) {
    if (!g_native_ok.load(std::memory_order_relaxed)) {
        fr_01123b20(c);
        return;
    }
    const uint32_t in = Arg(c, 0), in_len = Arg(c, 1), out = Arg(c, 2), out_len_p = Arg(c, 3);
    const uint32_t cap = R32(out_len_p);
    if (g_shadow_left.load(std::memory_order_relaxed) > 0 && g_shadow_left.fetch_sub(1) > 0) {
        // Native into a scratch buffer, then the original into the real one; compare.
        std::vector<uint8_t> mine(cap);
        size_t n = cap;
        const int r = hot_lzo::Lzo1xDecompressSafe(Ptr<uint8_t>(in), in_len, mine.data(), &n);
        fr_01123b20(c);  // does the return itself (ret_target, esp)
        const int r0 = int(c->eax);
        const uint32_t n0 = R32(out_len_p);
        const bool same = r == r0 && n == n0 && memcmp(mine.data(), Ptr<uint8_t>(out), n0) == 0;
        if (!same) {
            g_native_ok = false;
            Log("hot_lzo: MISMATCH in %u bytes -> native %d/%zu, original %d/%u; native LZO off", in_len, r, n, r0, n0);
        } else if (g_shadow_left.load() == 0) {
            Log("hot_lzo: %d shadow calls identical, native LZO on", kShadowCalls);
        }
        return;  // fr_ already did the return
    }
    size_t n = cap;
    const int r = hot_lzo::Lzo1xDecompressSafe(Ptr<uint8_t>(in), in_len, Ptr<uint8_t>(out), &n);
    W32(out_len_p, uint32_t(n));
    Return(c, uint32_t(r));
}
