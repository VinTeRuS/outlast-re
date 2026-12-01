// Mutexes (recursion, ownership, abandonment) and critical sections (recursion, TryEnter, contention).
#include "t.h"

static HANDLE mtx;
static CRITICAL_SECTION cs;
static volatile LONG inside, maxinside;
static int counter_cs, counter_mtx;

static DWORD WINAPI try_wait(LPVOID p) {
    DWORD r = WaitForSingleObject(mtx, 0);
    if (r == WAIT_OBJECT_0) ReleaseMutex(mtx);
    return r;
}
static DWORD WINAPI release_foreign(LPVOID p) {
    SetLastError(0);
    BOOL ok = ReleaseMutex(mtx);
    return ok ? 0 : GetLastError();
}
static DWORD WINAPI grab_and_die(LPVOID p) {  // exits holding the mutex: abandoned
    WaitForSingleObject(mtx, INFINITE);
    return 0;
}
static DWORD WINAPI blocked(LPVOID p) {
    DWORD r = WaitForSingleObject(mtx, 5000);
    if (r == WAIT_OBJECT_0 || r == WAIT_ABANDONED) ReleaseMutex(mtx);
    return r;
}
static DWORD WINAPI try_cs(LPVOID p) {
    BOOL ok = TryEnterCriticalSection(&cs);
    if (ok) LeaveCriticalSection(&cs);
    return ok;
}
static DWORD WINAPI worker(LPVOID p) {
    for (int i = 0; i < 2000; i++) {
        EnterCriticalSection(&cs);
        LONG n = InterlockedIncrement(&inside);
        if (n > maxinside) maxinside = n;
        counter_cs++;
        InterlockedDecrement(&inside);
        LeaveCriticalSection(&cs);
        WaitForSingleObject(mtx, INFINITE);
        counter_mtx++;
        ReleaseMutex(mtx);
    }
    return 0;
}

static DWORD run_thread(LPTHREAD_START_ROUTINE f) {
    HANDLE t = CreateThread(0, 0, f, 0, 0, 0);
    WaitForSingleObject(t, 5000);
    DWORD code = 99999;
    GetExitCodeThread(t, &code);
    CloseHandle(t);
    return code;
}

void run(void) {
    mtx = CreateMutexA(0, TRUE, 0);  // created owned
    P("owned by creator: other thread wait=%u\n", run_thread(try_wait));
    CHK("recursive wait", WaitForSingleObject(mtx, 0));
    CHK("release 1", ReleaseMutex(mtx));
    CHK("release 2", ReleaseMutex(mtx));
    CHK("release 3 (recursion 2 only)", ReleaseMutex(mtx));
    CHK("release not owned", ReleaseMutex(mtx));
    P("free now: other thread wait=%u\n", run_thread(try_wait));
    CHK("main wait", WaitForSingleObject(mtx, 0));
    P("foreign release error=%u\n", run_thread(release_foreign));  // ERROR_NOT_OWNER 288
    ReleaseMutex(mtx);

    // a waiter gets the mutex when the owner releases
    WaitForSingleObject(mtx, 0);
    HANDLE t = CreateThread(0, 0, blocked, 0, 0, 0);
    Sleep(100);
    DWORD still = WaitForSingleObject(t, 0);
    ReleaseMutex(mtx);
    DWORD done = WaitForSingleObject(t, 5000);
    DWORD code;
    GetExitCodeThread(t, &code);
    P("blocked thread: while held=%u after release=%u result=%u\n", still, done, code);
    CloseHandle(t);

    // abandoned: owner thread died holding it
    P("grab_and_die thread=%u\n", run_thread(grab_and_die));
    CHK("abandoned wait", WaitForSingleObject(mtx, 0));
    CHK("then recursive", WaitForSingleObject(mtx, 0));
    ReleaseMutex(mtx); ReleaseMutex(mtx);
    CloseHandle(mtx);

    // critical section
    InitializeCriticalSection(&cs);
    EnterCriticalSection(&cs);
    EnterCriticalSection(&cs);
    DWORD c1 = run_thread(try_cs);
    LeaveCriticalSection(&cs);
    DWORD c2 = run_thread(try_cs);
    LeaveCriticalSection(&cs);
    DWORD c3 = run_thread(try_cs);
    BOOL c4 = TryEnterCriticalSection(&cs);
    DWORD c5 = run_thread(try_cs);
    LeaveCriticalSection(&cs);
    P("cs: held x2 -> %u, held x1 -> %u, free -> %u, same-thread try=%d, then other=%u\n", c1, c2, c3, c4, c5);

    // contention: 4 threads, non-atomic counters guarded by the two locks
    mtx = CreateMutexA(0, FALSE, 0);
    HANDLE th[4];
    for (int i = 0; i < 4; i++) th[i] = CreateThread(0, 0, worker, 0, 0, 0);
    WaitForMultipleObjects(4, th, TRUE, 20000);
    P("counters cs=%d mtx=%d max inside=%d\n", counter_cs, counter_mtx, (int)maxinside);
    DeleteCriticalSection(&cs);
}
