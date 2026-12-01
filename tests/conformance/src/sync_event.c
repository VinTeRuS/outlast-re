// Events: manual/auto reset, SetEvent/ResetEvent, waiters woken one vs all, timeouts, bad handles.
#include "t.h"

static volatile LONG woken;
static DWORD WINAPI waiter(LPVOID ev) {
    DWORD r = WaitForSingleObject((HANDLE)ev, INFINITE);
    InterlockedIncrement(&woken);
    return r;
}

static void spawn3(HANDLE ev, HANDLE* th) {
    for (int i = 0; i < 3; i++) th[i] = CreateThread(0, 0, waiter, ev, 0, 0);
}

void run(void) {
    HANDLE m = CreateEventA(0, TRUE, FALSE, 0);   // manual, not signaled
    P("manual: wait0=%u", WaitForSingleObject(m, 0));
    P(" set=%d", SetEvent(m));
    P(" wait=%u wait=%u", WaitForSingleObject(m, 0), WaitForSingleObject(m, 0));
    P(" reset=%d wait=%u\n", ResetEvent(m), WaitForSingleObject(m, 0));

    HANDLE a = CreateEventA(0, FALSE, TRUE, 0);   // auto, signaled
    P("auto: wait=%u wait=%u", WaitForSingleObject(a, 0), WaitForSingleObject(a, 0));
    SetEvent(a); SetEvent(a);                       // no counting
    P(" setx2: wait=%u wait=%u\n", WaitForSingleObject(a, 0), WaitForSingleObject(a, 0));

    DWORD t0 = GetTickCount();
    DWORD r = WaitForSingleObject(a, 60);
    DWORD dt = GetTickCount() - t0;
    P("timeout: r=%u elapsed_ok=%d\n", r, dt >= 45 && dt < 2000);

    // auto-reset: one SetEvent wakes exactly one of three waiters
    HANDLE th[3];
    woken = 0;
    spawn3(a, th);
    Sleep(150);
    P("auto waiters: before=%d", (int)woken);
    SetEvent(a); Sleep(150);
    P(" after1=%d", (int)woken);
    SetEvent(a); Sleep(150);
    P(" after2=%d", (int)woken);
    SetEvent(a);
    WaitForMultipleObjects(3, th, TRUE, INFINITE);
    P(" after3=%d\n", (int)woken);

    // manual-reset: one SetEvent releases all
    woken = 0;
    spawn3(m, th);
    Sleep(150);
    P("manual waiters: before=%d", (int)woken);
    SetEvent(m);
    WaitForMultipleObjects(3, th, TRUE, INFINITE);
    P(" after=%d still_set=%u\n", (int)woken, WaitForSingleObject(m, 0));
    for (int i = 0; i < 3; i++) CloseHandle(th[i]);

    // thread exit codes through the wait
    DWORD code = 123;
    HANDLE t = CreateThread(0, 0, waiter, m, 0, 0);
    P("thread: wait=%u", WaitForSingleObject(t, 5000));
    GetExitCodeThread(t, &code);
    P(" code=%u\n", code);

    // bad handles
    CHK("bad wait", WaitForSingleObject((HANDLE)0x12340, 0));
    CHK("bad close", CloseHandle((HANDLE)0x12340));
    CHK("close", CloseHandle(m));
    CHK("wait closed", WaitForSingleObject(m, 0));
    CHK("close again", CloseHandle(m));
    CHK("set closed", SetEvent(m));
    CHK("reset closed", ResetEvent(m));
    SetLastError(77);
    P("lasterr %u\n", GetLastError());
    CloseHandle(a);
}
