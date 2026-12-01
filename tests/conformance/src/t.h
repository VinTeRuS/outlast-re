// Freestanding test support: no C runtime (the host exports kernel32 only), output through WriteFile.
#pragma once
#include <windows.h>
#include <stdarg.h>

static HANDLE g_out;

static void out(const char* s, int n) {
    DWORD w;
    if (!g_out) g_out = GetStdHandle(STD_OUTPUT_HANDLE);
    WriteFile(g_out, s, n, &w, 0);
}

// %d %u %x %X %c %s, optional 0-pad width, ll prefix; floats are printed as hex bits (fb/db)
static void say(const char* f, ...) {
    char b[512];
    int n = 0;
    va_list ap;
    va_start(ap, f);
    for (; *f && n < 440; f++) {
        if (*f != '%') { b[n++] = *f; continue; }
        f++;
        int pad = 0, ll = 0;
        char z = ' ';
        if (*f == '0') { z = '0'; f++; }
        while (*f >= '0' && *f <= '9') pad = pad * 10 + *f++ - '0';
        while (*f == 'l') { ll++; f++; }
        char t[24];
        int k = 0;
        if (*f == 's') {
            const char* s = va_arg(ap, const char*);
            while (*s) b[n++] = *s++;
            continue;
        }
        if (*f == 'c') { b[n++] = (char)va_arg(ap, int); continue; }
        unsigned long long v;
        int neg = 0;
        if (*f == 'd') {
            long long s = ll ? va_arg(ap, long long) : va_arg(ap, int);
            if (s < 0) { neg = 1; v = -(unsigned long long)s; } else v = s;
        } else {
            v = ll ? va_arg(ap, unsigned long long) : va_arg(ap, unsigned);
        }
        unsigned base = (*f == 'x' || *f == 'X') ? 16 : 10;
        do { int d = v % base; t[k++] = d < 10 ? '0' + d : (*f == 'X' ? 'A' : 'a') + d - 10; v /= base; } while (v);
        if (neg) t[k++] = '-';
        while (k < pad) t[k++] = z;
        while (k) b[n++] = t[--k];
    }
    va_end(ap);
    out(b, n);
}

union fbits { float f; unsigned u; };
union dbits { double d; unsigned long long u; };
static unsigned fb(float f) { union fbits x; x.f = f; return x.u; }
static unsigned long long db(double d) { union dbits x; x.d = d; return x.u; }
#define P(...) say(__VA_ARGS__)
// Print `label: result, GetLastError()` of one call (argument evaluation order is unspecified, so never mix calls in P)
#define CHK(label, expr) do { SetLastError(0); unsigned r_ = (unsigned)(expr); DWORD e_ = GetLastError(); P(label ": r=%u err=%u\n", r_, e_); } while (0)

// Rolling checksum for table-driven tests: fin() prints one line per group (build with -DVERBOSE to see every value).
static unsigned g_h = 2166136261u;
static void mix(unsigned v) {
#ifdef VERBOSE
    say(" %08x", v);
#endif
    g_h = (g_h ^ v) * 16777619u;
}
static void fin(const char* name) {
#ifdef VERBOSE
    say(" | ");
#endif
    say("%s %08x\n", name, g_h);
    g_h = 2166136261u;
}

// Entry: each test defines `void run(void)`; END proves the test ran to the end.
void run(void);
void __cdecl start(void) {
    run();
    P("END\n");
    ExitProcess(0);
}

void* memset(void* d, int c, size_t n) { char* p = d; while (n--) *p++ = (char)c; return d; }
void* memcpy(void* d, const void* s, size_t n) { char* p = d; const char* q = s; while (n--) *p++ = *q++; return d; }
