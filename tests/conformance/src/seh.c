// SEH chain at fs:[0]: RaiseException walks the handlers (ContinueSearch / ContinueExecution, exception record fields),
// RtlUnwind calls the handlers below the target with EXCEPTION_UNWINDING and unlinks them.
#include "t.h"

typedef struct Reg { struct Reg* prev; void* handler; int id; } Reg;

static Reg* head(void) { Reg* h; __asm__ volatile("movl %%fs:0, %0" : "=r"(h)); return h; }
static void set_head(Reg* h) { __asm__ volatile("movl %0, %%fs:0" : : "r"(h) : "memory"); }
static void push(Reg* r, void* handler, int id) { r->prev = head(); r->handler = handler; r->id = id; set_head(r); }

static int verdict[8];  // per frame id: what its handler returns

static int __attribute__((cdecl)) handler(EXCEPTION_RECORD* rec, Reg* frame, CONTEXT* ctx, void* disp) {
    P("  handler %d: code=%x unwinding=%d np=%u p0=%x\n", frame->id, rec->ExceptionCode,
      (rec->ExceptionFlags & 2) != 0, rec->NumberParameters, rec->NumberParameters ? (unsigned)rec->ExceptionInformation[0] : 0);
    return (rec->ExceptionFlags & 2) ? 1 : verdict[frame->id];
}

void run(void) {
    Reg f[3];  // the chain must be at ascending stack addresses
    Reg* a = &f[2], *b = &f[1], *c = &f[0];
    Reg* base = head();
    ULONG_PTR args[2] = {0x1234, 0x5678};

    push(a, handler, 1);
    push(b, handler, 2);
    verdict[2] = 1;  // ContinueSearch
    verdict[1] = 0;  // ContinueExecution
    P("raise\n");
    RaiseException(0xe0001234, 0, 2, args);
    P("resumed, head is b: %d\n", head() == b);

    push(c, handler, 3);
    verdict[3] = 1;
    P("raise 2\n");
    RaiseException(0xe0001235, 0, 0, 0);
    P("resumed 2\n");

    EXCEPTION_RECORD rec = {0};
    rec.ExceptionCode = 0xe0001236;
    P("unwind to a\n");
    RtlUnwind(a, 0, &rec, 0);
    P("head is a: %d, unwinding flag kept: %d\n", head() == a, (rec.ExceptionFlags & 2) != 0);
    set_head(base);
    P("END\n");
}
