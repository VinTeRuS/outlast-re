// String ops (both directions, rep prefixes, ecx = 0), partial registers, flag transfer, atomics, loop/jecxz,
// stack probes, switch tables, large frames.
#include "t.h"

static unsigned char A[64], B[64];
static void fill(void) {
    for (int i = 0; i < 64; i++) { A[i] = (unsigned char)(i * 37 + 5); B[i] = (unsigned char)(i * 11 + 200); }
}
static unsigned sum(const unsigned char* p, int n) { unsigned s = 0; while (n--) s = s * 31 + *p++; return s; }

static void strings(void) {
    unsigned char t[64];
    unsigned e0, e1, e2, e3;
    // forward and backward copies (std: from the end), byte/word/dword, overlapping
    fill();
    asm volatile("cld\n\trep movsb" : "=D"(e0), "=S"(e1), "=c"(e2) : "0"(B + 3), "1"(A + 7), "2"(20) : "memory");
    mix(sum(B, 64)); mix(e0 - (unsigned)B); mix(e1 - (unsigned)A);
    asm volatile("std\n\trep movsb\n\tcld" : "=D"(e0), "=S"(e1), "=c"(e2) : "0"(B + 40), "1"(A + 30), "2"(11) : "memory");
    mix(sum(B, 64)); mix(e0 - (unsigned)B); mix(e1 - (unsigned)A);
    asm volatile("cld\n\trep movsl" : "=D"(e0), "=S"(e1), "=c"(e2) : "0"(B + 8), "1"(A), "2"(5) : "memory");
    mix(sum(B, 64));
    asm volatile("std\n\trep movsw\n\tcld" : "=D"(e0), "=S"(e1), "=c"(e2) : "0"(B + 30), "1"(A + 22), "2"(7) : "memory");
    mix(sum(B, 64));
    // overlapping forward copy repeats the pattern (byte semantics)
    asm volatile("cld\n\trep movsb" : "=D"(e0), "=S"(e1), "=c"(e2) : "0"(B + 1), "1"(B), "2"(10) : "memory");
    mix(sum(B, 64));
    // stos
    asm volatile("cld\n\trep stosb" : "=D"(e0), "=c"(e2) : "0"(t), "a"(0x5a), "1"(17) : "memory");
    asm volatile("rep stosw" : "=D"(e0), "=c"(e2) : "0"(t + 17), "a"(0x1234), "1"(4) : "memory");
    asm volatile("rep stosl" : "=D"(e0), "=c"(e2) : "0"(t + 25), "a"(0xdeadbeefu), "1"(3) : "memory");
    mix(sum(t, 37)); mix(e0 - (unsigned)t);
    // scas / cmps with their flags (repne scasb: find; repe cmpsb: first difference)
    unsigned f;
    for (int needle = 0; needle < 256; needle += 51) {
        unsigned char* d = A;
        unsigned cnt = 64;
        asm volatile("cld\n\trepne scasb\n\tpushfl\n\tpopl %[f]" : "+D"(d), "+c"(cnt), [f] "=r"(f) : "a"(needle) : "cc", "memory");
        mix((unsigned)(d - A)); mix(cnt); mix(f & 0x41);
    }
    for (int n = 0; n < 8; n++) {
        unsigned char* p = A; unsigned char* q = B;
        unsigned cnt = n * 3;
        for (int i = 0; i < 30; i++) B[i] = A[i];
        B[n * 2] ^= 0x10;
        asm volatile("cld\n\trepe cmpsb\n\tpushfl\n\tpopl %[f]" : "+S"(p), "+D"(q), "+c"(cnt), [f] "=r"(f) : : "cc", "memory");
        mix((unsigned)(p - A)); mix(cnt); mix(f & 0xc5);
    }
    // ecx = 0 leaves the flags of the instruction before it (MSVC lmemfind relies on it)
    {
        unsigned char* p = A; unsigned char* q = B;
        unsigned cnt = 0;
        asm volatile("xorl %[f], %[f]\n\trepe cmpsb\n\tpushfl\n\tpopl %[f]" : "+S"(p), "+D"(q), "+c"(cnt), [f] "=&r"(f) : : "cc", "memory");
        mix(f & 0xc5);
        cnt = 0;
        asm volatile("cmpl $1, %[f]\n\trepne scasb\n\tpushfl\n\tpopl %[f]" : "+D"(q), "+c"(cnt), [f] "+r"(f) : "a"(0) : "cc", "memory");
        mix(f & 0xc5);
    }
    // lods / xlat / movs single
    unsigned char* s = A + 3; unsigned eax;
    asm volatile("cld\n\tlodsb" : "=a"(eax), "+S"(s)); mix(eax & 0xff); mix((unsigned)(s - A));
    asm volatile("std\n\tlodsl\n\tcld" : "=a"(eax), "+S"(s)); mix(eax); mix((unsigned)(s - A));
    unsigned char tab[256];
    for (int i = 0; i < 256; i++) tab[i] = (unsigned char)(255 - i);
    asm volatile("xlatb" : "=a"(eax) : "a"(0x1234567u), "b"(tab)); mix(eax);
    fin("strings");
}

static void partial(void) {
    unsigned a = 0x11223344, b = 0x55667788, c = 0x99aabbcc, d = 0x01020304;
    asm volatile("movb %%ah, %%al\n\tmovb %%bl, %%bh\n\tmovw %%cx, %%dx\n\tmovb %%dh, %%ch\n\txchgb %%dl, %%cl"
                 : "+a"(a), "+b"(b), "+c"(c), "+d"(d));
    mix(a); mix(b); mix(c); mix(d);
    asm volatile("incb %%ah\n\tdecb %%bh\n\tnegw %%cx\n\tnotb %%dl\n\taddw $0x8000, %%ax\n\torb $0x80, %%bl\n\tandw $0xfff0, %%dx"
                 : "+a"(a), "+b"(b), "+c"(c), "+d"(d) :: "cc");
    mix(a); mix(b); mix(c); mix(d);
    unsigned r1, r2, r3, r4, r5, r6;
    unsigned char sb = 0x90; unsigned short sw = 0x9876;
    asm("movsbl %[sb], %[r1]\n\tmovzbl %[sb], %[r2]\n\tmovswl %[sw], %[r3]\n\tmovzwl %[sw], %[r4]\n\tmovsbw %[sb], %%ax\n\tmovzwl %%ax, %[r5]"
        : [r1] "=r"(r1), [r2] "=r"(r2), [r3] "=r"(r3), [r4] "=r"(r4), [r5] "=r"(r5) : [sb] "m"(sb), [sw] "m"(sw) : "ax");
    mix(r1); mix(r2); mix(r3); mix(r4); mix(r5);
    unsigned x = 0x80000001;
    asm("cwtl\n\tcltd" : "=a"(r1), "=d"(r2) : "0"(x)); mix(r1); mix(r2);
    asm("cbtw\n\tcwtd" : "=a"(r1), "=d"(r2) : "0"(0xff80u), "1"(0u)); mix(r1); mix(r2);
    asm("bswap %0" : "=r"(r6) : "0"(0x11223344u)); mix(r6);
    asm("xchgb %%al, %%ah\n\txchg %%ax, %%bx" : "=a"(r1), "=b"(r2) : "0"(0x1234u), "1"(0xabcdu)); mix(r1); mix(r2);
    fin("partial");
}

static void flagxfer(void) {
    for (unsigned i = 0; i < 40; i++) {
        unsigned x = i * 0x01010101u + 0x7ffffff0, y = i ^ 0x55, ah, f, g;
        // lahf after an add, sahf to set flags from a chosen byte, then adc/jcc style readers
        asm volatile("addl %[y], %[x]\n\tlahf\n\tmovzbl %%ah, %[ah]" : [x] "+r"(x), [ah] "=a"(ah) : [y] "r"(y) : "cc");
        mix(x); mix(ah & 0xc5);
        unsigned sv = (i * 0x6d) & 0xd5;  // CF PF AF ZF SF
        asm volatile("movb %b[sv], %%ah\n\tsahf\n\tpushfl\n\tpopl %[f]\n\tsbbl %[g], %[g]" : [f] "=&r"(f), [g] "=&r"(g)
                     : [sv] "q"(sv) : "eax", "cc");
        mix(f & 0xc5); mix(g);
        // pushfd/popfd round trip incl. DF and the carry-consuming adc
        unsigned r;
        asm volatile("pushl %[v]\n\tpopfl\n\tmovl $0, %[r]\n\tadcl $5, %[r]\n\tsetz %%al\n\tcld"
                     : [r] "=&r"(r) : [v] "r"(0x202u | (i & 0xc5)) : "eax", "cc");
        mix(r);
        asm volatile("stc\n\tcmc\n\tsetc %%al\n\tclc\n\tadcl $0, %[x]" : [x] "+r"(y) :: "eax", "cc");
        mix(y);
    }
    fin("flagxfer");
}

static void atomics(void) {
    volatile unsigned m = 100;
    unsigned old, f;
    for (unsigned i = 0; i < 6; i++) {
        unsigned expect = i % 2 ? 100 : 7, repl = 50 + i;
        asm volatile("lock cmpxchgl %[r], %[m]\n\tpushfl\n\tpopl %[f]" : "=a"(old), [m] "+m"(m), [f] "=&r"(f) : "0"(expect), [r] "r"(repl) : "cc");
        mix(old); mix(m); mix(f & 0x40);
        m = 100;
    }
    unsigned v = 5;
    asm volatile("lock xaddl %[v], %[m]" : [v] "+r"(v), [m] "+m"(m)); mix(v); mix(m);
    asm volatile("xchgl %[v], %[m]" : [v] "+r"(v), [m] "+m"(m)); mix(v); mix(m);
    asm volatile("lock addl $3, %[m]\n\tlock incl %[m]\n\tlock decl %[m]\n\tlock orl $0x100, %[m]\n\tlock btsl $2, %[m]" : [m] "+m"(m) :: "cc");
    mix(m);
    asm volatile("lock btrl %[b], %[m]\n\tsbbl %[v], %[v]" : [m] "+m"(m), [v] "=r"(v) : [b] "r"(8u) : "cc"); mix(m); mix(v);
    unsigned long long q = 0x1122334455667788ULL, nq = 0xa1a2a3a4a5a6a7a8ULL, got;
    unsigned lo = (unsigned)q, hi = (unsigned)(q >> 32);
    volatile unsigned long long mem = q;
    asm volatile("lock cmpxchg8b %[m]\n\tsetz %%cl" : "=A"(got), [m] "+m"(mem) : "0"(q), "b"((unsigned)nq), "c"((unsigned)(nq >> 32)) : "cc");
    mix((unsigned)mem); mix((unsigned)(mem >> 32)); (void)lo; (void)hi; (void)got;
    asm volatile("lock cmpxchg8b %[m]" : "=A"(got), [m] "+m"(mem) : "0"(q), "b"(1u), "c"(2u) : "cc");
    mix((unsigned)got); mix((unsigned)(got >> 32));
    fin("atomics");
}

static void loops(void) {
    unsigned n = 0, k;
    asm volatile("movl $5, %%ecx\n1:\taddl %%ecx, %[n]\n\tloop 1b" : [n] "+r"(n) :: "ecx", "cc"); mix(n);
    asm volatile("movl $3, %%ecx\n\txorl %[k], %[k]\n1:\tincl %[k]\n\tloopne 1b" : [k] "=r"(k) :: "ecx", "cc"); mix(k);
    asm volatile("xorl %%ecx, %%ecx\n\tmovl $1, %[k]\n\tjecxz 1f\n\tmovl $2, %[k]\n1:" : [k] "=r"(k) :: "ecx", "cc"); mix(k);
    fin("loops");
}

// switch jump tables, with a default and holes
static int sw(int x) {
    switch (x) {
        case 0: return 11; case 1: return 22; case 2: return 33; case 3: return 44; case 5: return 66;
        case 6: return 77; case 7: return 88; case 8: return 99; case 9: return 110; case 11: return 132;
        default: return -1;
    }
}
static unsigned fibr(unsigned n) { return n < 2 ? n : fibr(n - 1) + fibr(n - 2); }
static unsigned big(unsigned seed) {  // frame > 4 KiB: stack probe (__chkstk_ms)
    volatile unsigned char buf[20000];
    for (int i = 0; i < 20000; i += 997) buf[i] = (unsigned char)(seed + i);
    unsigned s = 0;
    for (int i = 0; i < 20000; i += 997) s += buf[i];
    return s;
}
typedef unsigned (*fp)(unsigned);
static unsigned f1(unsigned x) { return x + 1; }
static unsigned f2(unsigned x) { return x * 3; }
static unsigned f3(unsigned x) { return x ^ 0xff; }

static void control(void) {
    for (int i = -2; i < 14; i++) mix((unsigned)sw(i));
    mix(fibr(15));
    mix(big(3)); mix(big(200));
    fp t[3] = {f1, f2, f3};
    unsigned v = 7;
    for (int i = 0; i < 9; i++) v = t[i % 3](v);
    mix(v);
    fin("control");
}

void run(void) {
    strings(); partial(); flagxfer(); atomics(); loops(); control();
}
