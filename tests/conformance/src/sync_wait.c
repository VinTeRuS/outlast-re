// WaitForMultipleObjects: any/all, lowest index wins, side effects only for what is taken, mixed object types,
// timeouts, abandoned mutexes, thread handles, invalid arguments.
#include "t.h"

static HANDLE ev[3];
static HANDLE sem, mtx;

static DWORD WINAPI signal_later(LPVOID p) {
    Sleep(100);
    SetEvent((HANDLE)p);
    return 7;
}
static DWORD WINAPI die_holding(LPVOID p) {
    WaitForSingleObject(mtx, INFINITE);
    return 0;
}
static DWORD WINAPI quick(LPVOID p) { return (DWORD)(size_t)p; }

static DWORD wait_any(int n, DWORD ms) { return WaitForMultipleObjects(n, ev, FALSE, ms); }
static DWORD wait_all(int n, DWORD ms) { return WaitForMultipleObjects(n, ev, TRUE, ms); }
static void clear(void) { for (int i = 0; i < 3; i++) ResetEvent(ev[i]); }
static DWORD poll(int i) { return WaitForSingleObject(ev[i], 0); }

void run(void) {
    for (int i = 0; i < 3; i++) ev[i] = CreateEventA(0, FALSE, FALSE, 0);  // auto-reset

    P("none: any=%u all=%u\n", wait_any(3, 0), wait_all(3, 0));
    SetEvent(ev[1]);
    DWORD r = wait_any(3, 0);
    P("any, #1 set: %u; consumed: #1=%u\n", r, poll(1));
    SetEvent(ev[0]); SetEvent(ev[2]);
    r = wait_any(3, 0);
    DWORD p0 = poll(0), p2 = poll(2);
    P("any, #0 and #2 set: %u; left: #0=%u #2=%u\n", r, p0, p2);   // lowest wins, only it is consumed
    clear();

    // wait-all takes nothing until every object is signaled
    SetEvent(ev[0]); SetEvent(ev[2]);
    r = wait_all(3, 20);
    p0 = poll(0); p2 = poll(2);
    P("all, 2 of 3: %u; still set: #0=%u #2=%u\n", r, p0, p2);
    SetEvent(ev[0]); SetEvent(ev[1]); SetEvent(ev[2]);
    r = wait_all(3, 0);
    P("all, 3 of 3: %u; consumed: %u %u %u\n", r, poll(0), poll(1), poll(2));
    clear();

    // order of the array decides, not the order of signaling
    SetEvent(ev[2]); SetEvent(ev[1]);
    HANDLE rev[3] = {ev[2], ev[1], ev[0]};
    r = WaitForMultipleObjects(3, rev, FALSE, 0);
    P("reversed array: %u\n", r);
    clear();

    // blocking until another thread signals
    HANDLE t = CreateThread(0, 0, signal_later, ev[2], 0, 0);
    r = wait_any(3, INFINITE);
    P("blocked any: %u\n", r);
    WaitForSingleObject(t, 5000); CloseHandle(t);
    DWORD t0 = GetTickCount();
    r = wait_any(3, 80);
    DWORD dt = GetTickCount() - t0;
    P("timeout: %u elapsed_ok=%d\n", r, dt >= 60 && dt < 2000);

    // mixed types: semaphore units and mutex ownership are taken, manual events are not
    sem = CreateSemaphoreA(0, 2, 4, 0);
    mtx = CreateMutexA(0, FALSE, 0);
    HANDLE man = CreateEventA(0, TRUE, TRUE, 0);
    HANDLE mixed[3] = {sem, mtx, man};
    r = WaitForMultipleObjects(3, mixed, TRUE, 0);
    LONG prev;
    ReleaseSemaphore(sem, 1, &prev);
    DWORD again = WaitForMultipleObjects(3, mixed, TRUE, 0);   // mutex is recursive, semaphore had 1 left
    DWORD manual = WaitForSingleObject(man, 0);
    P("mixed all: %u, sem count after first=%d, second=%u, manual still=%u\n", r, (int)prev, again, manual);

    // abandoned mutex inside an array: WAIT_ABANDONED_0 + index
    ReleaseMutex(mtx); ReleaseMutex(mtx);
    HANDLE th = CreateThread(0, 0, die_holding, 0, 0, 0);
    WaitForSingleObject(th, 5000); CloseHandle(th);
    HANDLE mx[2] = {man, mtx};
    ResetEvent(man);
    HANDLE amb[2] = {ev[0], mtx};
    r = WaitForMultipleObjects(2, amb, FALSE, 0);
    P("abandoned in array: %u\n", r);
    (void)mx;

    // thread handles: STILL_ACTIVE, exit codes
    HANDLE ts[3];
    for (int i = 0; i < 3; i++) ts[i] = CreateThread(0, 0, quick, (LPVOID)(size_t)(10 + i), 0, 0);
    r = WaitForMultipleObjects(3, ts, TRUE, 5000);
    DWORD c[3];
    for (int i = 0; i < 3; i++) GetExitCodeThread(ts[i], &c[i]);
    P("threads all: %u codes %u %u %u\n", r, c[0], c[1], c[2]);
    r = WaitForMultipleObjects(3, ts, FALSE, 0);   // finished threads stay signaled
    P("threads any again: %u\n", r);
    HANDLE slow = CreateThread(0, 0, signal_later, ev[0], CREATE_SUSPENDED, 0);
    DWORD code;
    GetExitCodeThread(slow, &code);
    P("suspended thread exit code=%u resume prev=%u\n", code, ResumeThread(slow));
    WaitForSingleObject(slow, 5000);
    GetExitCodeThread(slow, &code);
    P("finished code=%u\n", code);

    // invalid arguments
    CHK("count 0", WaitForMultipleObjects(0, ev, FALSE, 0));
    CHK("count 65", WaitForMultipleObjects(65, ev, FALSE, 0));
    HANDLE badh[2] = {ev[0], (HANDLE)0x5550};
    CHK("bad handle in array", WaitForMultipleObjects(2, badh, FALSE, 0));
    HANDLE one[1] = {ev[1]};
    SetEvent(ev[1]);
    CHK("count 1", WaitForMultipleObjects(1, one, TRUE, 0));
}
