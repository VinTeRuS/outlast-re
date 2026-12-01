// Semaphores: max count, ReleaseSemaphore over the maximum (FALSE, ERROR_TOO_MANY_POSTS, count unchanged), previous
// counts, blocked waiters.
#include "t.h"

static HANDLE sem;
static volatile LONG got;
static DWORD WINAPI taker(LPVOID p) {
    if (WaitForSingleObject(sem, 3000) == WAIT_OBJECT_0) InterlockedIncrement(&got);
    return 0;
}

static int drain(HANDLE h) {  // how many units can be taken right now
    int n = 0;
    while (WaitForSingleObject(h, 0) == WAIT_OBJECT_0) n++;
    return n;
}

#define REL(label, n) do { prev = -99; SetLastError(0); BOOL ok_ = ReleaseSemaphore(sem, n, &prev); DWORD e_ = GetLastError(); \
    P(label ": ok=%d err=%u prev=%d\n", ok_, e_, ok_ ? (int)prev : 0); } while (0)

void run(void) {
    LONG prev;
    sem = CreateSemaphoreA(0, 2, 5, 0);
    P("create ok=%d\n", sem != 0);
    int w1 = WaitForSingleObject(sem, 0), w2 = WaitForSingleObject(sem, 0), w3 = WaitForSingleObject(sem, 0);
    P("wait %u %u %u\n", w1, w2, w3);
    REL("release1", 1);
    REL("release3", 3);        // 1 -> 4
    REL("over", 2);            // 4 + 2 > 5: FALSE, ERROR_TOO_MANY_POSTS, unchanged
    P("count unchanged: %d\n", drain(sem));  // 4 units
    REL("release5", 5);        // 0 -> 5, exactly full
    REL("full", 1);
    REL("zero", 0);
    REL("negative", -1);
    REL("huge", 0x7fffffff);
    P("full again: %d\n", drain(sem));
    CloseHandle(sem);

    CHK("initial>max", (sem = CreateSemaphoreA(0, 3, 2, 0)) != 0);
    CHK("max 0", (sem = CreateSemaphoreA(0, 0, 0, 0)) != 0);
    CHK("initial<0", (sem = CreateSemaphoreA(0, -1, 4, 0)) != 0);

    // blocked waiters: release 2 of 3 wakes two
    sem = CreateSemaphoreA(0, 0, 100, 0);
    HANDLE th[3];
    for (int i = 0; i < 3; i++) th[i] = CreateThread(0, 0, taker, 0, 0, 0);
    Sleep(150);
    P("waiters: got=%d\n", (int)got);
    REL("rel2", 2);
    Sleep(200);
    P("after2=%d\n", (int)got);
    REL("rel1", 1);
    WaitForMultipleObjects(3, th, TRUE, 5000);
    P("after3=%d\n", (int)got);

    // max 1: a binary semaphore
    HANDLE b = CreateSemaphoreA(0, 1, 1, 0);
    int t1 = WaitForSingleObject(b, 0), t2 = WaitForSingleObject(b, 10);
    P("binary: take=%u take=%u\n", t1, t2);
    sem = b;
    REL("bin rel", 1);
    REL("bin rel over", 1);
}
