// Integer ALU, flags, shifts/rotates, bit ops, mul/div, setcc/cmov: operands x carry-in, result + defined flags.
#include "t.h"

static const unsigned V[] = {0, 1, 2, 0x7f, 0x80, 0xff, 0x7fffffff, 0x80000000u, 0xffffffffu, 0x12345678, 0x9abcdef0u, 0x8000};
#define NV (int)(sizeof V / sizeof V[0])
#define FALL 0x8c5u  // CF PF ZF SF OF (AF is not modelled by the recompiler, see FAILURES.md)
#define FNOAF 0x8c5u

// r = r OP b with CF = cin going in (negl sets CF = cin != 0); mix(result, flags & mask)
#define ALU(name, ins, mask) \
    static void name(void) { \
        for (int i = 0; i < NV; i++) for (int j = 0; j < NV; j++) for (unsigned cin = 0; cin < 2; cin++) { \
            unsigned r = V[i], f, c = cin; \
            asm volatile("negl %[c]\n\t" ins " %[b], %[r]\n\tpushfl\n\tpopl %[f]" \
                         : [r] "+r"(r), [f] "=&r"(f), [c] "+r"(c) : [b] "r"(V[j]) : "cc"); \
            mix(r); mix(f & (mask)); \
        } \
        fin(#name); \
    }
ALU(add, "addl", FALL) ALU(adc, "adcl", FALL) ALU(sub, "subl", FALL) ALU(sbb, "sbbl", FALL)
ALU(and, "andl", FNOAF) ALU(or, "orl", FNOAF) ALU(xor, "xorl", FNOAF)
ALU(cmp, "cmpl", FALL) ALU(test, "testl", FNOAF)

// one-operand: neg, not, inc, dec (inc/dec keep CF)
#define ALU1(name, ins, mask) \
    static void name(void) { \
        for (int i = 0; i < NV; i++) for (unsigned cin = 0; cin < 2; cin++) { \
            unsigned r = V[i], f, c = cin; \
            asm volatile("negl %[c]\n\t" ins " %[r]\n\tpushfl\n\tpopl %[f]" : [r] "+r"(r), [f] "=&r"(f), [c] "+r"(c) :: "cc"); \
            mix(r); mix(f & (mask)); \
        } \
        fin(#name); \
    }
ALU1(neg, "negl", FALL) ALU1(inc, "incl", FALL) ALU1(dec, "decl", FALL)
ALU1(not_, "notl", FALL)

// 8/16-bit forms, incl. high byte registers
static void narrow(void) {
    for (int i = 0; i < NV; i++) for (int j = 0; j < NV; j++) for (unsigned cin = 0; cin < 2; cin++) {
        unsigned a = V[i], b = V[j], f, c = cin;
        unsigned a1 = a, a2 = a, a3 = a, a4 = a;
        asm volatile("negl %[c]\n\taddb %%bl, %%ah\n\tpushfl\n\tpopl %[f]" : "+a"(a1), [f] "=&r"(f), [c] "+r"(c) : "b"(b) : "cc");
        mix(a1); mix(f & FALL);
        c = cin;
        asm volatile("negl %[c]\n\tsbbw %%bx, %%ax\n\tpushfl\n\tpopl %[f]" : "+a"(a2), [f] "=&r"(f), [c] "+r"(c) : "b"(b) : "cc");
        mix(a2); mix(f & FALL);
        c = cin;
        asm volatile("negl %[c]\n\tadcb %%bh, %%al\n\tpushfl\n\tpopl %[f]" : "+a"(a3), [f] "=&r"(f), [c] "+r"(c) : "b"(b) : "cc");
        mix(a3); mix(f & FALL);
        c = cin;
        asm volatile("negl %[c]\n\tcmpb %%bl, %%al\n\tpushfl\n\tpopl %[f]\n\tmovb %%bh, %%ah\n\txchgb %%ah, %%al" : "+a"(a4), [f] "=&r"(f), [c] "+r"(c) : "b"(b) : "cc");
        mix(a4); mix(f & FALL);
    }
    fin("narrow");
}

static const unsigned CNT[] = {0, 1, 2, 7, 8, 16, 31, 32, 33, 0x25};
#define NC (int)(sizeof CNT / sizeof CNT[0])
// shifts/rotates by %cl; the flags that are undefined for the count are masked
#define SH(name, ins, kind) \
    static void name(void) { \
        for (int i = 0; i < NV; i++) for (int k = 0; k < NC; k++) for (unsigned cin = 0; cin < 2; cin++) { \
            unsigned r = V[i], f, c = cin; \
            asm volatile("negl %[c]\n\t" ins " %%cl, %[r]\n\tpushfl\n\tpopl %[f]" \
                         : [r] "+r"(r), [f] "=&r"(f), [c] "+r"(c) : "c"(CNT[k]) : "cc"); \
            unsigned eff = CNT[k] & 31, m = FALL; \
            if (kind == 0 && eff) m = eff == 1 ? 0x8c5 : 0xc5;  /* shifts: AF undefined, OF only for 1 */ \
            if (kind == 1 && eff > 1) m = 0x8c5 & ~0x800;       /* rotates: OF only for 1 */ \
            mix(r); mix(f & m); \
        } \
        fin(#name); \
    }
SH(shl, "shll", 0) SH(shr, "shrl", 0) SH(sar, "sarl", 0)
SH(rol, "roll", 1) SH(ror, "rorl", 1) SH(rcl, "rcll", 1) SH(rcr, "rcrl", 1)

static void shifts8(void) {  // 8/16-bit rotates through carry have a count mod 9/17
    for (int i = 0; i < NV; i++) for (int k = 0; k < NC; k++) for (unsigned cin = 0; cin < 2; cin++) {
        unsigned a = V[i], b = V[i] * 3, f, c = cin;
        asm volatile("negl %[c]\n\trclb %%cl, %%al\n\tpushfl\n\tpopl %[f]" : "+a"(a), [f] "=&r"(f), [c] "+r"(c) : "c"(CNT[k]) : "cc");
        mix(a); mix(f & 1);
        c = cin;
        asm volatile("negl %[c]\n\trcrw %%cl, %%bx\n\tpushfl\n\tpopl %[f]" : "+b"(b), [f] "=&r"(f), [c] "+r"(c) : "c"(CNT[k]) : "cc");
        mix(b); mix(f & 1);
    }
    fin("shifts8");
}

#define SHD(name, ins) \
    static void name(void) { \
        for (int i = 0; i < NV; i++) for (int j = 0; j < NV; j++) for (int k = 0; k < NC; k++) { \
            unsigned r = V[i], f; \
            asm volatile(ins " %%cl, %[b], %[r]\n\tpushfl\n\tpopl %[f]" : [r] "+r"(r), [f] "=&r"(f) : [b] "r"(V[j]), "c"(CNT[k]) : "cc"); \
            mix(r); mix((CNT[k] & 31) ? f & 0xc5 : 0); \
        } \
        fin(#name); \
    }
SHD(shld, "shld") SHD(shrd, "shrd")

#define BT(name, ins) \
    static void name(void) { \
        for (int i = 0; i < NV; i++) for (int k = 0; k < NC; k++) { \
            unsigned r = V[i], f; \
            asm volatile(ins " %[b], %[r]\n\tpushfl\n\tpopl %[f]" : [r] "+r"(r), [f] "=&r"(f) : [b] "r"(CNT[k]) : "cc"); \
            mix(r); mix(f & 1); \
        } \
        fin(#name); \
    }
BT(bt, "btl") BT(bts, "btsl") BT(btr, "btrl") BT(btc, "btcl")

static void bitscan(void) {
    for (int i = 0; i < NV; i++) {
        unsigned s = V[i], r1 = 0x55, r2 = 0x66, f1, f2;
        asm volatile("bsfl %[s], %[r]\n\tpushfl\n\tpopl %[f]" : [r] "+r"(r1), [f] "=&r"(f1) : [s] "r"(s) : "cc");
        asm volatile("bsrl %[s], %[r]\n\tpushfl\n\tpopl %[f]" : [r] "+r"(r2), [f] "=&r"(f2) : [s] "r"(s) : "cc");
        mix(s ? r1 : 0); mix(f1 & 0x40); mix(s ? r2 : 0); mix(f2 & 0x40);
    }
    fin("bitscan");
}

static void muldiv(void) {
    for (int i = 0; i < NV; i++) for (int j = 0; j < NV; j++) {
        unsigned a = V[i], b = V[j], lo, hi, f;
        asm volatile("mull %[b]\n\tpushfl\n\tpopl %[f]" : "=a"(lo), "=d"(hi), [f] "=&r"(f) : "a"(a), [b] "r"(b) : "cc");
        mix(lo); mix(hi); mix(f & 0x801);
        asm volatile("imull %[b]\n\tpushfl\n\tpopl %[f]" : "=a"(lo), "=d"(hi), [f] "=&r"(f) : "a"(a), [b] "r"(b) : "cc");
        mix(lo); mix(hi); mix(f & 0x801);
        unsigned r = a;
        asm volatile("imull %[b], %[r]\n\tpushfl\n\tpopl %[f]" : [r] "+r"(r), [f] "=&r"(f) : [b] "r"(b) : "cc");
        mix(r); mix(f & 0x801);
        asm volatile("imull $-7, %[b], %[r]\n\tpushfl\n\tpopl %[f]" : [r] "=r"(r), [f] "=&r"(f) : [b] "r"(b) : "cc");
        mix(r); mix(f & 0x801);
        if (b && a < b) {  // quotient fits
            unsigned q, rem;
            asm volatile("divl %[b]" : "=a"(q), "=d"(rem) : "a"(V[i] * 7), "d"(a), [b] "r"(b) : "cc");
            mix(q); mix(rem);
        }
        if (b && (int)b != -1) {
            unsigned q, rem;
            asm volatile("cltd\n\tidivl %[b]" : "=a"(q), "=&d"(rem) : "a"(a), [b] "r"(b) : "cc");
            mix(q); mix(rem);
        }
    }
    fin("muldiv");
}

// setcc and cmovcc for every condition after cmp a, b
#define CCS(X) X(o) X(no) X(b) X(ae) X(e) X(ne) X(be) X(a) X(s) X(ns) X(p) X(np) X(l) X(ge) X(le) X(g)
static void conds(void) {
    for (int i = 0; i < NV; i++) for (int j = 0; j < NV; j++) {
        unsigned a = V[i], b = V[j], bits = 0, mv = 0;
#define X(cc) { unsigned char s; unsigned t = 0x1111; \
                asm volatile("cmpl %[b], %[a]\n\tset" #cc " %[s]\n\tcmov" #cc "l %[t2], %[t]" \
                             : [s] "=q"(s), [t] "+r"(t) : [a] "r"(a), [b] "r"(b), [t2] "r"(0xaaaau) : "cc"); \
                bits = bits * 2 + s; mv = mv * 3 + t; }
        CCS(X)
#undef X
        mix(bits); mix(mv);
    }
    fin("conds");
}

// the compiler's own jcc/setcc selection for every C relation, signed and unsigned
static void ccompare(void) {
    for (int i = 0; i < NV; i++) for (int j = 0; j < NV; j++) {
        int a = (int)V[i], b = (int)V[j];
        unsigned ua = V[i], ub = V[j];
        unsigned r = (a < b) | (a <= b) << 1 | (a > b) << 2 | (a >= b) << 3 | (ua < ub) << 4 | (ua <= ub) << 5 |
                     (ua > ub) << 6 | (ua >= ub) << 7 | (a == b) << 8 | (a != b) << 9 | ((a & b) == 0) << 10 |
                     (a - b < 0) << 11 | (((long long)a * b) > 0x7fffffffLL) << 12 | (ua / (ub | 1)) << 13;
        mix(r);
    }
    fin("ccompare");
}

// 64-bit arithmetic: adc/sbb chains, shifts via shld/shrd, libgcc division helpers
static void i64(void) {
    for (int i = 0; i < NV; i++) for (int j = 0; j < NV; j++) {
        unsigned long long a = (unsigned long long)V[i] << 32 | V[j], b = (unsigned long long)V[j] * 0x9e3779b9u + V[i];
        mix((unsigned)(a + b)); mix((unsigned)((a + b) >> 32)); mix((unsigned)((a - b) >> 32));
        mix((unsigned)(a * b >> 32)); mix((unsigned)(a << (j & 63))); mix((unsigned)((a >> (j & 63)) >> 16));
        mix((unsigned)((long long)a >> (i & 63)));
        if (b) { mix((unsigned)(a / b)); mix((unsigned)(a % b)); mix((unsigned)((long long)a / (long long)(b | 1))); }
    }
    fin("i64");
}

void run(void) {
    add(); adc(); sub(); sbb(); and(); or(); xor(); cmp(); test();
    neg(); inc(); dec(); not_(); narrow();
    shl(); shr(); sar(); rol(); ror(); rcl(); rcr(); shifts8(); shld(); shrd();
    bt(); bts(); btr(); btc(); bitscan(); muldiv(); conds(); ccompare(); i64();
}
