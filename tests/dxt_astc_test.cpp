// DXT -> ASTC (dxt_astc.h) judged by the GPU's own ASTC decoder: random blocks, or a FILE of dumped levels
// ({kind 1/5, width, height, 0} + blocks), against the reference DXT decode. The application uses DXT1 only; kind 5 is
// measured too.
//   g++ -O2 -std=c++17 tests/dxt_astc_test.cpp -lEGL -lGLESv2 -o /tmp/dxt_astc_test && /tmp/dxt_astc_test [FILE]
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES3/gl32.h>
#include <cstdio>
#include <cstdlib>
#include <cmath>
#include <random>
#include <vector>
#include <map>
#include <algorithm>
#include "../src/native/dxt.h"
#include "../src/native/dxt_astc.h"
int main(int argc, char** av) {
    EGLDisplay d = eglGetPlatformDisplay(EGL_PLATFORM_SURFACELESS_MESA, EGL_DEFAULT_DISPLAY, nullptr);
    eglInitialize(d, 0, 0); eglBindAPI(EGL_OPENGL_ES_API);
    EGLint ca[] = {EGL_CONTEXT_MAJOR_VERSION, 3, EGL_CONTEXT_MINOR_VERSION, 2, EGL_NONE};
    EGLContext x = eglCreateContext(d, EGL_NO_CONFIG_KHR, 0, ca); if (!eglMakeCurrent(d, 0, 0, x)) return puts("no context"), 1;
    printf("%s\n", glGetString(GL_RENDERER));
    const char* cs = "#version 320 es\nlayout(local_size_x=8,local_size_y=8) in; precision highp float; precision highp sampler2D; layout(binding=0) uniform sampler2D t; layout(std430,binding=0) buffer B{uint o[];};"
        "void main(){ivec2 p=ivec2(gl_GlobalInvocationID.xy); o[p.y*2048+p.x]=packUnorm4x8(texelFetch(t,p,0));}";
    GLuint sh = glCreateShader(GL_COMPUTE_SHADER); glShaderSource(sh, 1, &cs, 0); glCompileShader(sh); char lg[500] = ""; glGetShaderInfoLog(sh, 500, 0, lg); if (*lg) puts(lg);
    GLuint pr = glCreateProgram(); glAttachShader(pr, sh); glLinkProgram(pr); glUseProgram(pr);
    GLuint ssbo; glGenBuffers(1, &ssbo); glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, ssbo); glBufferData(GL_SHADER_STORAGE_BUFFER, 2048 * 2048 * 4, 0, GL_STREAM_READ);
    FILE* f = argc > 1 ? fopen(av[1], "rb") : tmpfile(); uint32_t h[4];
    if (argc < 2) {
        std::mt19937 rnd(1);
        for (uint32_t kind : {1u, 5u}) { uint32_t hd[4] = {kind, 2048, 2048, 0}; fwrite(hd, 4, 4, f); for (int i = 0; i < 512 * 512 * (kind == 1 ? 2 : 4); ++i) { uint32_t r = rnd(); fwrite(&r, 4, 1, f); } }
        rewind(f);
    }
    struct T { int k; unsigned n; double se = 0, sea = 0; int mc = 0, ma = 0; unsigned bad = 0; }; std::vector<T> tex;
    std::vector<uint8_t> blocks, astc; std::vector<uint32_t> want, owner;
    double cls_se[4][2] = {}; int cls_m[4][2] = {}; uint64_t cls_n[4] = {}; std::vector<uint8_t> cls; uint64_t hist[2][9] = {};
    auto flush = [&] {
        if (owner.empty()) return; size_t n = owner.size(); astc.resize(512 * 512 * 16);
        GLuint t; glGenTextures(1, &t); glBindTexture(GL_TEXTURE_2D, t); glTexStorage2D(GL_TEXTURE_2D, 1, GL_COMPRESSED_RGBA_ASTC_4x4, 2048, 2048);
        glCompressedTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 2048, 2048, GL_COMPRESSED_RGBA_ASTC_4x4, 512 * 512 * 16, astc.data());
        glDispatchCompute(256, 256, 1); glMemoryBarrier(GL_BUFFER_UPDATE_BARRIER_BIT); if (int e = glGetError()) printf("gl %x\n", e);
        auto* o = (uint32_t*)glMapBufferRange(GL_SHADER_STORAGE_BUFFER, 0, 2048 * 2048 * 4, GL_MAP_READ_BIT);
        for (size_t i = 0; i < n; ++i) { T& T_ = tex[owner[i]]; int bm = 0; for (int p = 0; p < 16; ++p) {
            uint32_t g = o[(i / 512 * 4 + p / 4) * 2048 + i % 512 * 4 + p % 4], w = want[i * 16 + p];  // got RGBA, want BGRA
            int dr = int(g & 255) - int(w >> 16 & 255), dg = int(g >> 8 & 255) - int(w >> 8 & 255), db = int(g >> 16 & 255) - int(w & 255), da = int(g >> 24) - int(w >> 24);
            int mc = std::max({abs(dr), abs(dg), abs(db)}), ma = abs(da); if (T_.k == 1 && !(w >> 24)) mc = 0; else { double e = (dr * dr + dg * dg + db * db) / 3.; T_.se += e; cls_se[cls[i]][0] += e; }
            T_.sea += da * da; cls_se[cls[i]][1] += da * da; T_.mc = std::max(T_.mc, mc); T_.ma = std::max(T_.ma, ma); cls_m[cls[i]][0] = std::max(cls_m[cls[i]][0], mc); cls_m[cls[i]][1] = std::max(cls_m[cls[i]][1], ma); bm = std::max(bm, std::max(mc, ma));
            auto hb = [](int v) { return v == 0 ? 0 : v == 1 ? 1 : v == 2 ? 2 : v <= 4 ? 3 : v <= 8 ? 4 : v <= 16 ? 5 : v <= 32 ? 6 : v <= 64 ? 7 : 8; }; ++hist[0][hb(mc)]; ++hist[1][hb(ma)]; }
            if (bm > 8) ++T_.bad; ++cls_n[cls[i]]; }
        glUnmapBuffer(GL_SHADER_STORAGE_BUFFER); glDeleteTextures(1, &t); owner.clear(); want.clear(); cls.clear(); };
    astc.resize(512 * 512 * 16);
    while (fread(h, 4, 4, f) == 4) { unsigned n = ((h[1] + 3) / 4) * ((h[2] + 3) / 4), bs = h[0] == 1 ? 8 : 16; blocks.resize(n * bs); if (fread(blocks.data(), bs, n, f) != n) break; tex.push_back({int(h[0]), n});
        for (unsigned i = 0; i < n; ++i) { const uint8_t* b = &blocks[i * bs]; uint8_t* o = &astc[owner.size() * 16]; uint32_t px[16]; if (h[0] == 1) dxt_astc::Block<1>(b, o); else dxt_astc::Block<5>(b, o);
            dxt::RefBlock(int(h[0]), b, reinterpret_cast<uint8_t(*)[4]>(px));
            int m = o[0] | (o[1] & 7) << 8; cls.push_back(m == 0x42 ? 0 : m == 0x51 ? 1 : m == 0x451 ? 2 : 3); want.insert(want.end(), px, px + 16); owner.push_back(tex.size() - 1); if (owner.size() == 512 * 512) flush(); } }
    flush();
    const char* nm[] = {"four colours", "three colours", "holes", "two planes"};
    for (int c = 0; c < 4; ++c) if (cls_n[c]) printf("%-14s blocks %8llu  rms colour %.2f alpha %.2f  max colour %d alpha %d\n", nm[c], (unsigned long long)cls_n[c], sqrt(cls_se[c][0] / cls_n[c] / 16), sqrt(cls_se[c][1] / cls_n[c] / 16), cls_m[c][0], cls_m[c][1]);
    puts("pixels by error 0 1 2 -4 -8 -16 -32 -64 more"); for (auto& r : hist) { for (auto v : r) printf(" %llu", (unsigned long long)v); puts(""); }
    // Colour within a few steps everywhere, alpha exact but for the two-plane blocks (at most a sixth of their range).
    const bool ok = cls_m[0][0] <= 5 && cls_m[1][0] <= 3 && cls_m[2][0] <= 4 && cls_m[3][0] <= 8 && cls_m[0][1] <= 1 && !cls_m[1][1] && !cls_m[2][1] && cls_m[3][1] <= 48;
    puts(ok ? "ok" : "FAILED");
    return !ok;
}
