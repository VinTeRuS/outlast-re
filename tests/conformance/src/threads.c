// Threads and per-thread state: ids, suspend/resume, TLS, last error, Interlocked* (inline and the kernel32 exports),
// Sleep(0), setjmp per thread, VirtualAlloc/HeapAlloc.
#include "t.h"
#include "jmp.h"

static DWORD tls;
static volatile LONG counter;
static volatile LONG flag;
static LONG (WINAPI *pInc)(volatile LONG*), (WINAPI *pDec)(volatile LONG*), (WINAPI *pXchg)(volatile LONG*, LONG),
    (WINAPI *pAdd)(volatile LONG*, LONG), (WINAPI *pCas)(volatile LONG*, LONG, LONG);

static DWORD WINAPI tls_thread(LPVOID p) {
    P("  tls initial=%u err=%u\n", (unsigned)(size_t)TlsGetValue(tls), 0);  // always 0 in a new thread
    TlsSetValue(tls, p);
    SetLastError((DWORD)(size_t)p + 1000);
    Sleep(60);  // the others run in the meantime
    return (DWORD)(size_t)TlsGetValue(tls) * 100000 + GetLastError();
}

static DWORD WINAPI hammer(LPVOID p) {
    for (int i = 0; i < 20000; i++) {
        pInc(&counter);
        if (i % 3 == 0) pAdd(&counter, 2);
        if (i % 3 == 1) { pInc(&counter); pDec(&counter); }
        InterlockedIncrement(&counter);  // the compiler's lock xadd
        InterlockedExchangeAdd(&counter, -1);
    }
    return 0;
}

static DWORD WINAPI pingpong(LPVOID p) {  // Sleep(0) must let the other side run
    for (int i = 0; i < 50; i++) {
        while (flag != 1) Sleep(0);
        flag = 0;
    }
    return 0;
}

static DWORD WINAPI jumper(LPVOID p) {
    jb b;
    volatile unsigned sum = 0;
    for (volatile int i = 0; i < 500; i++) {
        int r = my_setjmp(b);
        if (r == 0) { sum += i; if (i % 2) my_longjmp(b, i + 1); }
        else sum += r * 3;
    }
    return sum;
}

static DWORD WINAPI id_thread(LPVOID p) { return GetCurrentThreadId(); }

void run(void) {
    HMODULE k = GetModuleHandleA("kernel32.dll");
    pInc = (void*)GetProcAddress(k, "InterlockedIncrement");
    pDec = (void*)GetProcAddress(k, "InterlockedDecrement");
    pXchg = (void*)GetProcAddress(k, "InterlockedExchange");
    pAdd = (void*)GetProcAddress(k, "InterlockedExchangeAdd");
    pCas = (void*)GetProcAddress(k, "InterlockedCompareExchange");
    P("exports: %d %d %d %d %d\n", pInc != 0, pDec != 0, pXchg != 0, pAdd != 0, pCas != 0);

    volatile LONG v = 10;
    LONG r1 = pInc(&v), r2 = pDec(&v), r3 = pXchg(&v, 50), r4 = pAdd(&v, 7), r5 = pCas(&v, 99, 57), r6 = pCas(&v, 1, 57);
    P("interlocked: %d %d %d %d %d %d v=%d\n", (int)r1, (int)r2, (int)r3, (int)r4, (int)r5, (int)r6, (int)v);

    HANDLE h[4];
    for (int i = 0; i < 4; i++) h[i] = CreateThread(0, 0, hammer, 0, 0, 0);
    WaitForMultipleObjects(4, h, TRUE, 30000);
    P("counter %d\n", (int)counter);
    for (int i = 0; i < 4; i++) CloseHandle(h[i]);

    // thread ids
    DWORD id1 = 0, id2 = 0;
    HANDLE a = CreateThread(0, 0, id_thread, 0, 0, &id1);
    HANDLE b = CreateThread(0, 0, id_thread, 0, 0, &id2);
    WaitForSingleObject(a, 5000); WaitForSingleObject(b, 5000);
    DWORD ra, rb;
    GetExitCodeThread(a, &ra); GetExitCodeThread(b, &rb);
    DWORD me = GetCurrentThreadId();
    P("ids: reported==own %d %d, distinct %d, nonzero %d\n", id1 == ra, id2 == rb, id1 != id2 && id1 != me && id2 != me, id1 && id2 && me);

    // suspend / resume counts
    HANDLE s = CreateThread(0, 0, id_thread, 0, CREATE_SUSPENDED, 0);
    Sleep(50);
    DWORD ec;
    GetExitCodeThread(s, &ec);
    DWORD w = WaitForSingleObject(s, 50);
    DWORD p1 = ResumeThread(s);
    WaitForSingleObject(s, 5000);
    P("suspended: code=%u wait=%u resume prev=%u\n", ec, w, p1);

    // TLS and last error are per thread
    tls = TlsAlloc();
    TlsSetValue(tls, (LPVOID)5);
    SetLastError(555);
    HANDLE t[3];
    for (int i = 0; i < 3; i++) t[i] = CreateThread(0, 0, tls_thread, (LPVOID)(size_t)(i + 1), 0, 0);
    WaitForMultipleObjects(3, t, TRUE, 5000);
    DWORD c[3];
    for (int i = 0; i < 3; i++) GetExitCodeThread(t[i], &c[i]);
    P("tls/err results %u %u %u; main tls=%u err=%u\n", c[0], c[1], c[2], (unsigned)(size_t)TlsGetValue(tls), GetLastError());
    P("tlsfree=%d\n", TlsFree(tls));

    // yielding
    flag = 0;
    HANDLE pp = CreateThread(0, 0, pingpong, 0, 0, 0);
    for (int i = 0; i < 50; i++) {
        flag = 1;
        while (flag != 0) Sleep(0);
    }
    P("pingpong joined=%u\n", WaitForSingleObject(pp, 5000));

    // setjmp/longjmp on several threads at once
    HANDLE j[3];
    for (int i = 0; i < 3; i++) j[i] = CreateThread(0, 0, jumper, 0, 0, 0);
    WaitForMultipleObjects(3, j, TRUE, 10000);
    DWORD js[3];
    for (int i = 0; i < 3; i++) GetExitCodeThread(j[i], &js[i]);
    P("jumpers %u %u %u\n", js[0], js[1], js[2]);

    // memory
    unsigned char* m = VirtualAlloc(0, 0x20000, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    int ok = m != 0;
    if (m) {
        for (int i = 0; i < 0x20000; i += 4096) m[i] = (unsigned char)i;
        int sum = 0;
        for (int i = 0; i < 0x20000; i += 4096) sum += m[i];
        int zero = m[1] == 0 && m[0x1ffff] == 0;
        int freed = VirtualFree(m, 0, MEM_RELEASE);
        P("virtualalloc ok=%d zero=%d sum=%d free=%d\n", ok, zero, sum, freed);
    }
    HANDLE heap = GetProcessHeap();
    unsigned char* hp = HeapAlloc(heap, HEAP_ZERO_MEMORY, 1000);
    int hz = 1;
    for (int i = 0; i < 1000; i++) hz &= hp[i] == 0;
    int hf = HeapFree(heap, 0, hp);
    P("heap zeroed=%d free=%d\n", hz, hf);
    LARGE_INTEGER q1, q2, fr;
    QueryPerformanceFrequency(&fr);
    QueryPerformanceCounter(&q1);
    Sleep(20);
    QueryPerformanceCounter(&q2);
    P("qpc: freq>0=%d advanced=%d\n", fr.QuadPart > 0, q2.QuadPart > q1.QuadPart);
}
