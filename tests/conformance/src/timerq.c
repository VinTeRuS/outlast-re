// Timer queues: one-shot and periodic timers call back on another thread, DeleteTimerQueueTimer(INVALID_HANDLE_VALUE)
// waits for a running callback, nothing fires after deletion.
#define _WIN32_WINNT 0x0600
#include "t.h"

static volatile LONG once, periodic, other_thread;
static DWORD mainthread;
static VOID CALLBACK cb_once(PVOID p, BOOLEAN fired) {
    if (GetCurrentThreadId() != mainthread) other_thread = 1;
    InterlockedIncrement(&once);
}
static VOID CALLBACK cb_periodic(PVOID p, BOOLEAN fired) { Sleep(20); InterlockedIncrement(&periodic); }

void run(void) {
    mainthread = GetCurrentThreadId();
    HANDLE q = CreateTimerQueue(), t1 = 0, t2 = 0, t3 = 0;
    P("queue ok=%d\n", q != 0);
    P("create1=%d ", CreateTimerQueueTimer(&t1, q, cb_once, 0, 30, 0, 0));
    P("create2=%d\n", CreateTimerQueueTimer(&t2, q, cb_periodic, 0, 10, 40, 0));
    Sleep(300);
    P("once=%d other_thread=%d periodic_ge3=%d\n", (int)once, (int)other_thread, periodic >= 3);
    P("delete2=%d ", DeleteTimerQueueTimer(q, t2, INVALID_HANDLE_VALUE));
    LONG n = periodic;
    Sleep(150);
    P("stopped=%d\n", n == periodic);
    P("delete1=%d\n", DeleteTimerQueueTimer(q, t1, INVALID_HANDLE_VALUE));
    CreateTimerQueueTimer(&t3, q, cb_once, 0, 100000, 0, 0);
    P("deleteEx=%d once=%d\n", DeleteTimerQueueEx(q, INVALID_HANDLE_VALUE), (int)once);
}
