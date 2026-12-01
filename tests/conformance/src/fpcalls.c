// Compiler-generated x87 code: values returned in st0, live across calls, casts via fistp + control word changes,
// compare chains, deep expression stacks, 64-bit conversions.
#include "t.h"

static double  __attribute__((noinline)) dmul(double a, double b) { return a * b; }
static float   __attribute__((noinline)) fsum3(float a, float b, float c) { return a + b + c; }
static double  __attribute__((noinline)) hornerd(const double* c, int n, double x) { double r = 0; while (n--) r = r * x + *c++; return r; }
static double  __attribute__((noinline)) newton(double v) { double x = v > 1 ? v / 2 : 1; for (int i = 0; i < 40; i++) x = 0.5 * (x + v / x); return x; }
static int     __attribute__((noinline)) d2i(double d) { return (int)d; }
static long long __attribute__((noinline)) d2ll(double d) { return (long long)d; }
static unsigned __attribute__((noinline)) d2u(double d) { return (unsigned)d; }
static double  __attribute__((noinline)) ll2d(long long v) { return (double)v; }
static double  __attribute__((noinline)) u2d(unsigned v) { return (double)v; }
static float   __attribute__((noinline)) d2f(double d) { return (float)d; }
static int     __attribute__((noinline)) cmpd(double a, double b) { return (a < b) | (a <= b) << 1 | (a > b) << 2 | (a >= b) << 3 | (a == b) << 4 | (a != b) << 5; }
static double  __attribute__((noinline)) deep(double a, double b, double c, double d, double e, double f, double g) {
    return (a + (b * (c - (d / (e + (f * (g + 1.0)))))) * (a - b)) + (c * d - e * f) / (g + 2.0);
}
static double (*volatile fnp)(double, double) = dmul;
static double __attribute__((noinline)) viaptr(double a, double b) { return fnp(a, b) + fnp(b, a); }
static double __attribute__((noinline)) rec(int n, double x) { return n == 0 ? x : rec(n - 1, x * 1.5) - n * 0.25; }
static double __attribute__((noinline)) fabsd(double x) { return x < 0 ? -x : x; }
static float __attribute__((noinline)) clampf(float x, float lo, float hi) { return x < lo ? lo : x > hi ? hi : x; }
typedef struct { float x, y, z, w; } v4;
static v4 __attribute__((noinline)) vmad(v4 a, v4 b, float s) { v4 r = {a.x * b.x + s, a.y * b.y + s, a.z * b.z + s, a.w * b.w + s}; return r; }
static float __attribute__((noinline)) dot(const float* a, const float* b, int n) { float s = 0; while (n--) s += *a++ * *b++; return s; }

static const double DV[] = {0.0, -0.0, 0.5, 1.5, 2.5, -1.5, -2.5, 255.9, -255.9, 1e9, 2147483647.9, -2147483648.0, 4294967295.0,
                            4294967296.5, 1e15, 9.2e18, -9.2e18, 3.14159265358979, 1e-7, 123456789.125};
#define ND (int)(sizeof DV / sizeof DV[0])
static void pd(double d) { mix((unsigned)db(d)); mix((unsigned)(db(d) >> 32)); }

void run(void) {
    for (int i = 0; i < ND; i++) {
        double d = DV[i];
        mix(d2i(d)); mix((unsigned)d2ll(d)); mix((unsigned)(d2ll(d) >> 32));
        if (d >= 0 && d < 4294967296.0) mix(d2u(d));
        mix(fb(d2f(d)));
        pd(dmul(d, DV[(i + 3) % ND])); pd(hornerd(DV, 5, d / 1e3)); pd(viaptr(d, 1.25));
        for (int j = 0; j < ND; j++) mix(cmpd(d, DV[j]));
    }
    fin("casts");
    for (int i = 0; i < 10; i++) {
        pd(newton(1.0 + i * 7.31));
        pd(deep(1 + i, 2.5, i - 3.0, 0.5 + i, 4, 1.25 * i, 7));
        pd(rec(i, 1.0 + i));
    }
    fin("calls");
    mix(fb(fsum3(1.5f, 2.25f, -0.125f)));
    for (int i = 0; i < 10; i++) mix(fb(clampf(i * 1.7f - 3.0f, -1.0f, 5.0f)));
    v4 a = {1, 2, 3, 4}, b = {0.5f, 0.25f, -1, 2}, r = vmad(a, b, 0.125f);
    mix(fb(r.x)); mix(fb(r.y)); mix(fb(r.z)); mix(fb(r.w));
    float fa[8], fbv[8];
    for (int i = 0; i < 8; i++) { fa[i] = i * 0.3f + 1; fbv[i] = 5 - i * 0.7f; }
    mix(fb(dot(fa, fbv, 8)));
    pd(ll2d(0x7fffffffffffffffLL)); pd(ll2d(-0x123456789abcdefLL)); pd(u2d(0xffffffffu)); pd(u2d(0x80000000u));
    pd(fabsd(-3.5));
    fin("misc");
}
