// Interlocked SLists: LIFO order, depth, flush, pop on empty, and concurrent push/pop from several threads.
#define _WIN32_WINNT 0x0600
#include "t.h"

typedef struct { SLIST_ENTRY e; int v; int pad[2]; } __attribute__((aligned(16))) Node;
static SLIST_HEADER head __attribute__((aligned(16)));
static Node nodes[8];
static Node pool[3][200];
static volatile LONG popped;

static DWORD WINAPI worker(LPVOID p) {
    Node* mine = (Node*)p;
    for (int i = 0; i < 200; i++) InterlockedPushEntrySList(&head, &mine[i].e);
    for (int i = 0; i < 200; i++) {
        while (!InterlockedPopEntrySList(&head)) Sleep(0);  // other threads' entries count too
        InterlockedIncrement(&popped);
    }
    return 0;
}

void run(void) {
    InitializeSListHead(&head);
    P("empty: depth=%u pop=%d\n", QueryDepthSList(&head), InterlockedPopEntrySList(&head) != 0);
    for (int i = 0; i < 5; i++) {
        nodes[i].v = i;
        PSLIST_ENTRY prev = InterlockedPushEntrySList(&head, &nodes[i].e);
        P("push%d prev_ok=%d ", i, prev == (i ? &nodes[i - 1].e : 0));
    }
    P("\ndepth=%u\n", QueryDepthSList(&head));
    for (int i = 0; i < 2; i++) P("pop v=%d ", ((Node*)InterlockedPopEntrySList(&head))->v);
    P("depth=%u\n", QueryDepthSList(&head));
    PSLIST_ENTRY f = InterlockedFlushSList(&head);
    int n = 0, first = -1;
    for (PSLIST_ENTRY e = f; e; e = e->Next) { if (!n) first = ((Node*)e)->v; n++; }
    P("flush: n=%d first=%d depth=%u pop=%d\n", n, first, QueryDepthSList(&head), InterlockedPopEntrySList(&head) != 0);
    HANDLE th[3];
    for (int i = 0; i < 3; i++) th[i] = CreateThread(0, 0, worker, pool[i], 0, 0);
    WaitForMultipleObjects(3, th, TRUE, 10000);
    P("threads: popped=%d depth=%u\n", (int)popped, QueryDepthSList(&head));
}
