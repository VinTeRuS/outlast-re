// x87: arithmetic encodings (incl. the reversed sub/div forms), conversions and rounding modes, compare + status
// word, transcendentals (printed as float bits: libm and the FPU may differ in the last double bit), deep stacks.
#include "t.h"

static const double DV[] = {0.0, -0.0, 1.0, -1.0, 0.5, 1.5, 2.5, -2.5, 7.5, -2.25, 1e10, 3e9, -3e9, 1e19, 1e300};  // no double denormals: x87 rounds twice there
#define ND (int)(sizeof DV / sizeof DV[0])
static const unsigned long long SPECIAL[] = {0x7ff0000000000000ULL, 0xfff0000000000000ULL, 0x7ff8000000000000ULL,
                                              0xfff8000000000000ULL};  // inf -inf qnan -qnan
static double sp(int i) { union dbits x; x.u = SPECIAL[i]; return x.d; }
static double all(int i) { return i < ND ? DV[i] : sp(i - ND); }
#define NALL (ND + 4)

static void setcw(unsigned short cw) { asm volatile("fldcw %0" :: "m"(cw)); }

// raw encodings: dest/pop variants differ between AT&T and Intel mnemonics, so bytes it is. st0 = b, st1 = a.
#define OPS(X) X(d8,c1,0) X(d8,c9,0) X(d8,e1,0) X(d8,e9,0) X(d8,f1,0) X(d8,f9,0) \
               X(dc,c1,0) X(dc,c9,0) X(dc,e1,0) X(dc,e9,0) X(dc,f1,0) X(dc,f9,0) \
               X(de,c1,1) X(de,c9,1) X(de,e1,1) X(de,e9,1) X(de,f1,1) X(de,f9,1)
static void arith(void) {
    for (int i = 0; i < NALL; i++) for (int j = 0; j < NALL; j++) {
        double a = all(i), b = all(j), r0 = 0, r1 = 0;
        if (i >= ND + 2 && j >= ND + 2) continue;  // NaN op NaN: x87 and C pick different operands (FAILURES.md)
#define X(p, q, n) \
        asm volatile("fldl %2\n\tfldl %3\n\t.byte 0x" #p ",0x" #q "\n\tfstpl %0\n\t" \
                     ".if " #n "\n\t.else\n\tfstpl %1\n\t.endif" : "=m"(r0), "=m"(r1) : "m"(a), "m"(b) : "st", "st(1)"); \
        mix((unsigned)db(r0)); mix((unsigned)(db(r0) >> 32)); if (!n) { mix((unsigned)db(r1)); mix((unsigned)(db(r1) >> 32)); }
        OPS(X)
#undef X
    }
    fin("arith");
}

static void arith_mem(void) {  // memory forms: m32/m64 operands, integer operands
    for (int i = 0; i < ND; i++) for (int j = 0; j < ND; j++) {
        double a = DV[i], b = DV[j], r;
        float f = (float)b;
        int n32 = (int)(b > 2e9 ? 7 : b < -2e9 ? -7 : b);
        short n16 = (short)n32;
#define M(ins, x) asm volatile("fldl %1\n\t" ins " %2\n\tfstpl %0" : "=m"(r) : "m"(a), "m"(x) : "st"); mix((unsigned)db(r)); mix((unsigned)(db(r) >> 32));
        M("fadds", f) M("fsubs", f) M("fsubrs", f) M("fmuls", f) M("fdivs", f) M("fdivrs", f)
        M("faddl", b) M("fsubl", b) M("fsubrl", b) M("fmull", b) M("fdivl", b) M("fdivrl", b)
        M("fiaddl", n32) M("fisubl", n32) M("fisubrl", n32) M("fimull", n32) M("fidivl", n32) M("fidivrl", n32)
        M("fiadds", n16) M("fimuls", n16) M("fidivs", n16) M("fisubrs", n16)
#undef M
    }
    fin("arith_mem");
}

static void unary(void) {
    for (int i = 0; i < NALL; i++) {
        double a = all(i), r;
#define U(ins) asm volatile("fldl %1\n\t" ins "\n\tfstpl %0" : "=m"(r) : "m"(a) : "st"); mix((unsigned)db(r)); mix((unsigned)(db(r) >> 32));
        U("fchs") U("fabs") U("fsqrt") U("fld %%st(0)\n\tfmulp") U("fld1\n\tfxch\n\tfdivrp") U("fldz\n\tfaddp")
#undef U
    }
    fin("unary");
}

static void consts(void) {
    double r[7];
    asm volatile("fld1\n\tfldl2t\n\tfldl2e\n\tfldpi\n\tfldlg2\n\tfldln2\n\tfldz\n\tfchs\n"
                 "fstpl %0\n\tfstpl %1\n\tfstpl %2\n\tfstpl %3\n\tfstpl %4\n\tfstpl %5\n\tfstpl %6"
                 : "=m"(r[0]), "=m"(r[1]), "=m"(r[2]), "=m"(r[3]), "=m"(r[4]), "=m"(r[5]), "=m"(r[6]) :: "st", "st(1)", "st(2)", "st(3)", "st(4)", "st(5)", "st(6)", "st(7)");
    for (int i = 0; i < 7; i++) { mix((unsigned)db(r[i])); mix((unsigned)(db(r[i]) >> 32)); }
    fin("consts");
}

static const unsigned short CW[] = {0x027f, 0x067f, 0x0a7f, 0x0e7f};  // nearest, down, up, truncate (53-bit precision)
static void fist(void) {
    for (int c = 0; c < 4; c++) {
        setcw(CW[c]);
        for (int i = 0; i < NALL; i++) {
            double a = all(i);
            short s16; int s32; long long s64; double r;
            asm volatile("fldl %4\n\tfistps %0\n\tfldl %4\n\tfistpl %1\n\tfldl %4\n\tfistpll %2\n\tfldl %4\n\tfrndint\n\tfstpl %3"
                         : "=m"(s16), "=m"(s32), "=m"(s64), "=m"(r) : "m"(a) : "st", "memory");
            mix((unsigned short)s16); mix((unsigned)s32); mix((unsigned)s64); mix((unsigned)(s64 >> 32));
            mix((unsigned)db(r)); mix((unsigned)(db(r) >> 32));
            asm volatile("fldl %1\n\tfistl %0\n\tfstp %%st(0)" : "=m"(s32) : "m"(a) : "st", "memory"); mix((unsigned)s32);
        }
    }
    setcw(0x027f);
    // the CRT's _ftol: fldcw trunc; fistp qword; fldcw back
    for (int i = 0; i < ND; i++) {
        double a = DV[i]; long long r; unsigned short old, tr = 0x0e7f;
        asm volatile("fnstcw %2\n\tfldcw %3\n\tfldl %4\n\tfistpll %0\n\tfldcw %2" : "=m"(r), "=m"(a), "=m"(old) : "m"(tr), "m"(DV[i]) : "st", "memory");
        mix((unsigned)r); mix((unsigned)(r >> 32)); mix(old);
    }
    // integer loads
    short a16 = -12345; int a32 = -2000000000; long long a64 = -0x7123456789abcdefLL; double d[3];
    asm volatile("filds %3\n\tfildl %4\n\tfildll %5\n\tfstpl %2\n\tfstpl %1\n\tfstpl %0" : "=m"(d[0]), "=m"(d[1]), "=m"(d[2]) : "m"(a16), "m"(a32), "m"(a64) : "st", "st(1)", "st(2)");
    for (int i = 0; i < 3; i++) { mix((unsigned)db(d[i])); mix((unsigned)(db(d[i]) >> 32)); }
    fin("fist");
}

static void precision(void) {  // 24-bit precision control (what Direct3D sets): the sum rounds to single
    double r[3];
    double a = 16777216.0, b = 1.0, c = 3.0;
    setcw(0x007f);
    asm volatile("fldl %3\n\tfaddl %4\n\tfstpl %0\n\tfldl %3\n\tfdivl %5\n\tfstpl %1\n\tfldl %3\n\tfmull %5\n\tfaddl %4\n\tfstpl %2"
                 : "=m"(r[0]), "=m"(r[1]), "=m"(r[2]) : "m"(a), "m"(b), "m"(c) : "st");
    setcw(0x027f);
    for (int i = 0; i < 3; i++) { mix((unsigned)db(r[i])); mix((unsigned)(db(r[i]) >> 32)); }
    fin("precision");
}

static void memfmt(void) {  // m32 / m64 / m80 loads and stores, NaN payloads, denormals
    for (int i = 0; i < NALL; i++) {
        double a = all(i), r64; float r32; unsigned char t[10];
        asm volatile("fldl %3\n\tfsts %0\n\tfstl %1\n\tfstpt %2" : "=m"(r32), "=m"(r64), "=m"(t) : "m"(a) : "st");
        mix(fb(r32)); mix((unsigned)db(r64)); mix((unsigned)(db(r64) >> 32));
        double back;
        asm volatile("fldt %1\n\tfstpl %0" : "=m"(back) : "m"(t) : "st");
        mix((unsigned)db(back)); mix((unsigned)(db(back) >> 32));
        float f = (float)a, g;
        asm volatile("flds %1\n\tfstps %0" : "=m"(g) : "m"(f) : "st"); mix(fb(g));
    }
    unsigned dn = 0x00000001, dn2 = 0x007fffff; double r;
    asm volatile("flds %1\n\tfstpl %0" : "=m"(r) : "m"(dn) : "st"); mix((unsigned)db(r)); mix((unsigned)(db(r) >> 32));
    asm volatile("flds %1\n\tfstpl %0" : "=m"(r) : "m"(dn2) : "st"); mix((unsigned)db(r)); mix((unsigned)(db(r) >> 32));
    fin("memfmt");
}

// status word after compares: C0 C2 C3 only (the C1 and TOP bits are not modelled by anyone)
#define CC 0x4500
static void compare(void) {
    for (int i = 0; i < NALL; i++) for (int j = 0; j < NALL; j++) {
        double a = all(i), b = all(j);
        unsigned short s1, s2, s3, s4, s5; unsigned f1, f2, f3;
        asm volatile("fldl %6\n\tfldl %7\n\tfcom %%st(1)\n\tfnstsw %0\n\tfucom %%st(1)\n\tfnstsw %1\n\tfcompp\n\tfnstsw %2"
                     : "=m"(s1), "=m"(s2), "=m"(s3) , "=m"(s4), "=m"(s5), "=m"(f1) : "m"(a), "m"(b) : "st", "st(1)");
        mix(s1 & CC); mix(s2 & CC); mix(s3 & CC);
        asm volatile("fldl %1\n\tfcompl %2\n\tfnstsw %%ax\n\tmovzwl %%ax, %0" : "=r"(f2) : "m"(a), "m"(b) : "st", "eax"); mix(f2 & CC);
        asm volatile("fldl %1\n\tfldl %2\n\tfucomip %%st(1), %%st\n\tpushfl\n\tpopl %0\n\tfstp %%st(0)" : "=r"(f1) : "m"(b), "m"(a) : "st", "st(1)", "cc");
        mix(f1 & 0x45);
        asm volatile("fldl %1\n\tfldl %2\n\tfcomip %%st(1), %%st\n\tpushfl\n\tpopl %0\n\tfstp %%st(0)" : "=r"(f3) : "m"(b), "m"(a) : "st", "st(1)", "cc");
        mix(f3 & 0x45);
        // fnstsw ax; sahf; jcc ladder - the classic compare idiom
        unsigned res;
        asm volatile("xorl %%ecx, %%ecx\n\txorl %%edx, %%edx\n\tfldl %1\n\tfldl %2\n\tfcompp\n\tfnstsw %%ax\n\tsahf\n\tsetb %%cl\n\tsete %%dl\n\tseta %%ch\n\tsetp %%dh\n"
                     "movzbl %%cl, %0\n\tmovzbl %%dl, %%ecx\n\tlea (%0,%%ecx,2), %0\n\tshr $8, %%edx\n\tlea (%0,%%edx,8), %0"
                     : "=&r"(res) : "m"(a), "m"(b) : "st", "st(1)", "eax", "ecx", "edx", "cc");
        mix(res);
        asm volatile("fldl %1\n\tfldl %2\n\tfcompp\n\tfnstsw %%ax\n\ttestb $0x41, %%ah\n\tsetz %%al\n\tmovzbl %%al, %0"
                     : "=r"(res) : "m"(a), "m"(b) : "st", "st(1)", "eax", "cc");
        mix(res);
    }
    for (int i = 0; i < ND; i++) {
        int n = (int)DV[i] > 1000 ? 1000 : (int)DV[i]; unsigned short s;
        asm volatile("fldl %1\n\tficoml %2\n\tfnstsw %0\n\tfstp %%st(0)" : "=m"(s) : "m"(DV[i]), "m"(n) : "st"); mix(s & CC);
    }
    fin("compare");
}

static void fxam(void) {
    for (int i = 0; i < NALL; i++) {
        double a = all(i); unsigned short s;
        asm volatile("fldl %1\n\tfxam\n\tfnstsw %0\n\tfstp %%st(0)" : "=m"(s) : "m"(a) : "st");
        mix(s & 0x4700);
    }
    fin("fxam");
}

static const double TV[] = {0.0, 0.5, 1.0, -1.0, 2.0, 0.7853981633974483, 3.0, -2.5, 10.0, 100.0, 1000.7, 0.001, -0.001, 1e5};
#define NT (int)(sizeof TV / sizeof TV[0])
static void trans(void) {
    for (int i = 0; i < NT; i++) {
        double a = TV[i], r, s;
#define T1(ins) asm volatile("fldl %1\n\t" ins "\n\tfstpl %0" : "=m"(r) : "m"(a) : "st"); mix(fb((float)r));
        T1("fsin") T1("fcos")
        asm volatile("fldl %2\n\tfsincos\n\tfstpl %0\n\tfstpl %1" : "=m"(r), "=m"(s) : "m"(a) : "st", "st(1)"); mix(fb((float)r)); mix(fb((float)s));
        asm volatile("fldl %2\n\tfptan\n\tfstpl %0\n\tfstpl %1" : "=m"(r), "=m"(s) : "m"(a) : "st", "st(1)"); mix(fb((float)r)); mix(fb((float)s));
        if (a >= -1 && a <= 1) { T1("f2xm1") }
        if (a > 0) { T1("fld1\n\tfxch\n\tfyl2x") T1("fldln2\n\tfxch\n\tfyl2x") T1("fldlg2\n\tfxch\n\tfyl2x") }
        T1("fld1\n\tfpatan")
        T1("fld %%st(0)\n\tfsqrt\n\tfpatan")
#undef T1
        for (int j = 0; j < NT; j++) {
            double b = TV[j];
#define T2(ins) asm volatile("fldl %2\n\tfldl %1\n\t" ins "\n\tfstpl %0" : "=m"(r) : "m"(a), "m"(b) : "st", "st(1)"); mix(fb((float)r));
            T2("fpatan")                       // atan2(b, a)
            T2("fscale\n\tfstp %%st(1)")       // a * 2^trunc(b) ... a is st0 here: fscale uses st1 = b
            if (a > 0) { T2("fyl2x") }         // b * log2(a)
#undef T2
        }
    }
    fin("trans");
}

static void prem(void) {  // exact results and the quotient bits in C0 C3 C1
    static const double X[] = {17.5, -17.5, 5.0, 1e10, 1.25, 0.0, 7.0};
    static const double Y[] = {5.0, -5.0, 0.75, 3.0, 1e-3, 1.0};
    for (int i = 0; i < 7; i++) for (int j = 0; j < 6; j++) {
        double r, e; unsigned short s;
        asm volatile("fldl %3\n\tfldl %4\n\tfprem\n\tfnstsw %2\n\tfstpl %0\n\tfstpl %1" : "=m"(r), "=m"(e), "=m"(s) : "m"(Y[j]), "m"(X[i]) : "st", "st(1)");
        mix((unsigned)db(r)); mix((unsigned)(db(r) >> 32)); mix(s & 0x4700);
        asm volatile("fldl %3\n\tfldl %4\n\tfprem1\n\tfnstsw %2\n\tfstpl %0\n\tfstpl %1" : "=m"(r), "=m"(e), "=m"(s) : "m"(Y[j]), "m"(X[i]) : "st", "st(1)");
        mix((unsigned)db(r)); mix((unsigned)(db(r) >> 32)); mix(s & 0x4700);
    }
    fin("prem");
}

static void stack(void) {  // 8 deep, fxch permutations, fcmov, ffree, fincstp-free usage
    double v[8] = {1, 2, 3, 4, 5, 6, 7, 8}, r[8];
    asm volatile("fldl %8\n\tfldl %9\n\tfldl %10\n\tfldl %11\n\tfldl %12\n\tfldl %13\n\tfldl %14\n\tfldl %15\n"   // st0 = v[7] .. st7 = v[0]
                 "fxch %%st(7)\n\tfxch %%st(3)\n\tfxch %%st(5)\n\tfxch %%st(1)\n"
                 "fstpl %0\n\tfstpl %1\n\tfstpl %2\n\tfstpl %3\n\tfstpl %4\n\tfstpl %5\n\tfstpl %6\n\tfstpl %7"
                 : "=m"(r[0]), "=m"(r[1]), "=m"(r[2]), "=m"(r[3]), "=m"(r[4]), "=m"(r[5]), "=m"(r[6]), "=m"(r[7])
                 : "m"(v[0]), "m"(v[1]), "m"(v[2]), "m"(v[3]), "m"(v[4]), "m"(v[5]), "m"(v[6]), "m"(v[7])
                 : "st", "st(1)", "st(2)", "st(3)", "st(4)", "st(5)", "st(6)", "st(7)");
    for (int i = 0; i < 8; i++) mix((unsigned)r[i]);
    double s;  // 8-deep sum with weights, popping through the whole stack
    asm volatile("fldl %1\n\tfldl %2\n\tfldl %3\n\tfldl %4\n\tfldl %5\n\tfldl %6\n\tfldl %7\n\tfldl %8\n"
                 "fmul %%st(1), %%st\n\tfaddp %%st, %%st(2)\n\tfmul %%st(2), %%st\n\tfaddp %%st, %%st(3)\n"
                 "faddp\n\tfaddp\n\tfaddp\n\tfaddp\n\tfaddp\n\tfstpl %0"
                 : "=m"(s) : "m"(v[0]), "m"(v[1]), "m"(v[2]), "m"(v[3]), "m"(v[4]), "m"(v[5]), "m"(v[6]), "m"(v[7])
                 : "st", "st(1)", "st(2)", "st(3)", "st(4)", "st(5)", "st(6)", "st(7)");
    mix((unsigned)db(s)); mix((unsigned)(db(s) >> 32));
    // fcmovcc after fucomi (c vs a): st0 = b when the condition holds
    for (int i = 0; i < NALL; i++) for (int j = 0; j < NALL; j += 3) {
        double a = all(i), c = all(j), b = 42.5, r;
#define CM(cc) asm volatile("fldl %1\n\tfldl %2\n\tfldl %3\n\tfucomi %%st(2), %%st\n\tfcmov" #cc " %%st(1), %%st\n\tfstpl %0\n\tfstp %%st(0)\n\tfstp %%st(0)" \
                       : "=m"(r) : "m"(a), "m"(b), "m"(c) : "st", "st(1)", "st(2)", "cc"); mix((unsigned)db(r)); mix((unsigned)(db(r) >> 32));
        CM(b) CM(e) CM(be) CM(u) CM(nb) CM(ne) CM(nbe) CM(nu)
#undef CM
    }
    fin("stack");
}

void run(void) {
    arith(); arith_mem(); unary(); consts(); fist(); precision(); memfmt(); compare(); fxam(); trans(); prem(); stack();
}
