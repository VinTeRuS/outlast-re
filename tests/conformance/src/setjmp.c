// setjmp/longjmp: nesting, deep unwinding, many iterations, registers.
#include "t.h"

#include "jmp.h"

static jb outer, inner;
static volatile int depth_seen;

static void __attribute__((noinline)) dive(int n, int v) {
    volatile char pad[200];
    pad[0] = (char)n;
    depth_seen = n;
    if (n == 0) my_longjmp(inner, v);
    dive(n - 1, v + pad[0]);
}

void run(void) {
    volatile int count = 0;
    int r = my_setjmp(inner);
    P("setjmp -> %d count %d\n", r, count);
    if (r < 4) { count++; dive(10 + r, r * 7); }
    P("after loop count %d depth %d\n", count, depth_seen);

    // value 0 becomes 1
    if ((r = my_setjmp(inner)) == 0) my_longjmp(inner, 0);
    P("zero -> %d\n", r);

    // nested buffers: the inner jump must not disturb the outer one
    volatile int stage = 0;
    if ((r = my_setjmp(outer)) == 0) {
        if ((r = my_setjmp(inner)) == 0) { stage = 1; my_longjmp(inner, 3); }
        P("inner caught %d stage %d\n", r, stage);
        stage = 2;
        my_longjmp(outer, 9);
    }
    P("outer caught %d stage %d\n", r, stage);

    // many iterations: a leaked or unbalanced stack would crash or drift
    volatile unsigned acc = 0;
    for (volatile int i = 0; i < 2000; i++) {
        if ((r = my_setjmp(inner)) == 0) dive(i % 7, i);
        acc += (unsigned)r + i;
    }
    P("acc %u\n", acc);

    // locals kept in callee-saved registers across the jump
    volatile unsigned a = 0x1111, b = 0x2222, c = 0x3333;
    if ((r = my_setjmp(inner)) == 0) { a = 1; b = 2; c = 3; dive(3, 5); }
    P("regs %x %x %x r %d\n", a, b, c, r);
}
