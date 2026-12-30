// Waits and wakes between threads and programs: nothing may be lost, taken twice or left asleep, whichever way Wine answers them.
#include <stdarg.h>
#include <stdio.h>
#include <windows.h>

#define THREADS 6
#define LONG_WAIT 20000

static LONG bad;
static LARGE_INTEGER hz;

static void say(const char *f, ...) {
    char line[300];
    DWORD n;
    va_list a;
    va_start(a, f);
    n = vsnprintf(line, sizeof line - 2, f, a);
    va_end(a);
    line[n++] = '\n';
    WriteFile(GetStdHandle(STD_ERROR_HANDLE), line, n, &n, NULL);
    line[n - 1] = 0;
}

static double now(void) {
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    return t.QuadPart * 1000.0 / hz.QuadPart;
}

static void check(const char *what, BOOL ok, double from, LONG a, LONG b) {
    if (!ok) InterlockedIncrement(&bad);
    say("guest: sync %s %s, %.0f ms (%ld %ld)", what, ok ? "ok" : "FAILED", now() - from, a, b);
}

static BOOL take(HANDLE h) { return WaitForSingleObject(h, LONG_WAIT) == WAIT_OBJECT_0; }

static void run(LPTHREAD_START_ROUTINE f, int n, void *arg) {
    HANDLE t[16];
    for (int i = 0; i < n; i++) t[i] = CreateThread(NULL, 0, f, arg ? arg : (void *)(INT_PTR)i, 0, NULL);
    for (int i = 0; i < n; i++) {
        if (WaitForSingleObject(t[i], 60000) != WAIT_OBJECT_0) InterlockedIncrement(&bad), say("guest: sync a thread did not end FAILED");
        CloseHandle(t[i]);
    }
}

// Two threads wake each other in turn
static HANDLE ping, pong;
static LONG turn, wrong;
#define ROUNDS 20000
static DWORD WINAPI answer(void *kind) {
    for (int i = 0; i < ROUNDS; i++) {
        if (!take(ping) || InterlockedExchange(&turn, 0) != 1) InterlockedIncrement(&wrong);
        if (kind) SetEvent(pong); else ReleaseSemaphore(pong, 1, NULL);
    }
    return 0;
}
static void in_turn(BOOL events) {
    double t = now();
    wrong = turn = 0;
    ping = events ? CreateEventA(NULL, FALSE, FALSE, NULL) : CreateSemaphoreA(NULL, 0, 1, NULL);
    pong = events ? CreateEventA(NULL, FALSE, FALSE, NULL) : CreateSemaphoreA(NULL, 0, 1, NULL);
    HANDLE h = CreateThread(NULL, 0, answer, (void *)(INT_PTR)events, 0, NULL);
    for (int i = 0; i < ROUNDS && wrong < 3; i++) {
        if (InterlockedExchange(&turn, 1)) InterlockedIncrement(&wrong);
        if (events) SetEvent(ping); else if (!ReleaseSemaphore(ping, 1, NULL)) InterlockedIncrement(&wrong);
        if (!take(pong)) InterlockedIncrement(&wrong);
    }
    if (WaitForSingleObject(h, 30000)) InterlockedIncrement(&wrong);
    check(events ? "events in turn" : "semaphores in turn", !wrong, t, ROUNDS, wrong);
    CloseHandle(h), CloseHandle(ping), CloseHandle(pong);
}

// Many threads give and take from the same semaphores, each in its own way: alone, one of several, all of several, or ready to be called away
static HANDLE first, second, nothing;
static LONG gave, took, calls;
#define EACH 6000
static DWORD WINAPI giver(void *arg) {
    for (int i = 0; i < EACH; i++) {
        LONG n = 1 + i % 3;
        InterlockedExchangeAdd(&gave, 2 * n);
        if (!ReleaseSemaphore(first, n, NULL) || !ReleaseSemaphore(second, n, NULL)) InterlockedIncrement(&wrong);
        if (!(i & 255)) Sleep(1);
    }
    return 0;
}
static DWORD WINAPI taker(void *arg) {
    const int way = (int)(INT_PTR)arg % 4;
    HANDLE both[3] = {nothing, first, second};
    for (;;) {
        DWORD r;
        if (way == 0) r = WaitForSingleObject(first, 1500);
        else if (way == 1) r = WaitForSingleObjectEx(second, 1500, TRUE);
        else if (way == 2) r = WaitForMultipleObjects(3, both, FALSE, 1500);
        else r = WaitForMultipleObjects(2, both + 1, TRUE, 1500);
        if (r == WAIT_TIMEOUT) {  // what is left when nobody gives any more goes one by one
            if (way == 3) return 0;
            continue_alone:
            while (WaitForSingleObject(first, 0) == WAIT_OBJECT_0 || WaitForSingleObject(second, 0) == WAIT_OBJECT_0) InterlockedIncrement(&took);
            return 0;
        }
        if (r == WAIT_IO_COMPLETION) continue;
        if (r == WAIT_FAILED || (way == 2 && r == WAIT_OBJECT_0)) { InterlockedIncrement(&wrong); goto continue_alone; }
        InterlockedExchangeAdd(&took, way == 3 ? 2 : 1);
    }
}
static void CALLBACK called(ULONG_PTR arg) { InterlockedIncrement(&calls); }
static void shared(void) {
    double t = now();
    HANDLE h[3 + 8];
    wrong = gave = took = calls = 0;
    first = CreateSemaphoreA(NULL, 0, 1000000, NULL), second = CreateSemaphoreA(NULL, 0, 1000000, NULL), nothing = CreateEventA(NULL, TRUE, FALSE, NULL);
    for (int i = 0; i < 8; i++) h[3 + i] = CreateThread(NULL, 0, taker, (void *)(INT_PTR)i, 0, NULL);
    for (int i = 0; i < 3; i++) h[i] = CreateThread(NULL, 0, giver, NULL, 0, NULL);
    for (int i = 0; i < 200; i++) QueueUserAPC(called, h[3 + 1], 0), Sleep(1);  // taker 1 waits in the way that lets it be called
    if (WaitForMultipleObjects(3, h, TRUE, 60000) == WAIT_TIMEOUT || WaitForMultipleObjects(8, h + 3, TRUE, 60000) == WAIT_TIMEOUT) InterlockedIncrement(&wrong);
    check("semaphores shared", !wrong && gave == took && calls > 0, t, gave, took);
    for (int i = 0; i < 11; i++) CloseHandle(h[i]);
    CloseHandle(first), CloseHandle(second), CloseHandle(nothing);
}

// One event lets all threads go, each time
static HANDLE go[2], here;
static LONG passed;
static DWORD WINAPI walker(void *arg) {
    for (int i = 0; i < 2000; i++) {
        if (!take(go[i & 1])) InterlockedIncrement(&wrong);
        InterlockedIncrement(&passed);
        ReleaseSemaphore(here, 1, NULL);
    }
    return 0;
}
static DWORD WINAPI gate(void *arg) {
    for (int i = 0; i < 2000; i++) {
        SetEvent(go[i & 1]);
        for (int k = 0; k < THREADS; k++) if (!take(here)) InterlockedIncrement(&wrong);
        if (passed != (i + 1) * THREADS) InterlockedIncrement(&wrong);
        ResetEvent(go[i & 1]);
    }
    return 0;
}
static void all_at_once(void) {
    double t = now();
    wrong = passed = 0;
    go[0] = CreateEventA(NULL, TRUE, FALSE, NULL), go[1] = CreateEventA(NULL, TRUE, FALSE, NULL), here = CreateSemaphoreA(NULL, 0, THREADS, NULL);
    HANDLE h = CreateThread(NULL, 0, gate, NULL, 0, NULL);
    run(walker, THREADS, NULL);
    if (WaitForSingleObject(h, 30000)) InterlockedIncrement(&wrong);
    check("event for all", !wrong, t, passed, wrong);
    CloseHandle(h), CloseHandle(go[0]), CloseHandle(go[1]), CloseHandle(here);
}

// A mutex keeps others out, and says so when its thread ended with it
static HANDLE lock;
static LONG inside, count;
static DWORD WINAPI locker(void *arg) {
    for (int i = 0; i < 3000; i++) {
        if (!take(lock) || !take(lock) || InterlockedIncrement(&inside) != 1) InterlockedIncrement(&wrong);
        count++;
        InterlockedDecrement(&inside);
        ReleaseMutex(lock), ReleaseMutex(lock);
    }
    return 0;
}
static DWORD WINAPI leaver(void *arg) { WaitForSingleObject(lock, 1000); return 0; }
static void locks(void) {
    double t = now();
    wrong = inside = count = 0;
    lock = CreateMutexA(NULL, FALSE, NULL);
    run(locker, THREADS, NULL);
    run(leaver, 1, lock);
    if (WaitForSingleObject(lock, 1000) != WAIT_ABANDONED) InterlockedIncrement(&wrong);
    ReleaseMutex(lock);
    check("mutex", !wrong && count == 3000 * THREADS, t, count, wrong);
    CloseHandle(lock);
}

static void edges(void) {
    double t = now(), before;
    LONG was = -1;
    HANDLE s = CreateSemaphoreA(NULL, 1, 2, NULL), e = CreateEventA(NULL, FALSE, FALSE, NULL), d;
    wrong = 0;
#define MUST(x) do { if (!(x)) { InterlockedIncrement(&wrong); say("guest: sync not so: %s", #x); } } while (0)
    MUST(ReleaseSemaphore(s, 1, &was) && was == 1);
    MUST(!ReleaseSemaphore(s, 1, &was) && GetLastError() == ERROR_TOO_MANY_POSTS);
    MUST(WaitForSingleObject(s, 0) == WAIT_OBJECT_0 && WaitForSingleObject(s, 0) == WAIT_OBJECT_0 && WaitForSingleObject(s, 0) == WAIT_TIMEOUT);
    before = now();
    MUST(WaitForSingleObject(s, 60) == WAIT_TIMEOUT);
    MUST(now() - before > 50 && now() - before < 400);
    MUST(DuplicateHandle(GetCurrentProcess(), s, GetCurrentProcess(), &d, 0, FALSE, DUPLICATE_SAME_ACCESS));
    MUST(ReleaseSemaphore(d, 2, NULL) && WaitForSingleObject(s, 0) == WAIT_OBJECT_0);
    CloseHandle(s);
    MUST(WaitForSingleObject(d, 0) == WAIT_OBJECT_0 && WaitForSingleObject(d, 0) == WAIT_TIMEOUT);
    MUST(SignalObjectAndWait(d, d, 100, FALSE) == WAIT_OBJECT_0);
    MUST(SignalObjectAndWait(e, d, 30, FALSE) == WAIT_TIMEOUT && WaitForSingleObject(e, 0) == WAIT_OBJECT_0);
    for (int i = 0; i < 3000; i++) {  // the same numbers come back for other things
        HANDLE x = i & 1 ? CreateSemaphoreA(NULL, 1, 1, NULL) : CreateEventA(NULL, i & 2, TRUE, NULL);
        if (WaitForSingleObject(x, 0) != WAIT_OBJECT_0 || (!(i & 1) && (i & 2) ? WaitForSingleObject(x, 0) != WAIT_OBJECT_0 : WaitForSingleObject(x, 0) != WAIT_TIMEOUT)) InterlockedIncrement(&wrong);
        CloseHandle(x);
    }
    MUST(WaitForSingleObject(s, 0) == WAIT_FAILED);
    check("edges", !wrong, t, 0, wrong);
    CloseHandle(d), CloseHandle(e);
}

// The same with another program
#define TO_CHILD "dd-sync-to"
#define FROM_CHILD "dd-sync-from"
static int child(void) {
    HANDLE to = OpenSemaphoreA(SEMAPHORE_ALL_ACCESS, FALSE, TO_CHILD), from = OpenSemaphoreA(SEMAPHORE_ALL_ACCESS, FALSE, FROM_CHILD);
    for (int i = 0; i < 3000; i++) if (!take(to) || !ReleaseSemaphore(from, 1, NULL)) return 1;
    return 0;
}
static void other_program(void) {
    double t = now();
    char line[MAX_PATH + 16];
    STARTUPINFOA si = {.cb = sizeof si};
    PROCESS_INFORMATION pi;
    DWORD code = 99;
    HANDLE to = CreateSemaphoreA(NULL, 0, 1, TO_CHILD), from = CreateSemaphoreA(NULL, 0, 1, FROM_CHILD);
    wrong = 0;
    GetModuleFileNameA(NULL, line, MAX_PATH);
    strcat(line, " child");
    if (!CreateProcessA(NULL, line, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi)) { check("another program", FALSE, t, GetLastError(), 0); return; }
    for (int i = 0; i < 3000 && !wrong; i++) if (!ReleaseSemaphore(to, 1, NULL) || !take(from)) InterlockedIncrement(&wrong);
    if (WaitForSingleObject(pi.hProcess, 20000)) InterlockedIncrement(&wrong);
    GetExitCodeProcess(pi.hProcess, &code);
    check("another program", !wrong && !code, t, wrong, code);
    CloseHandle(pi.hProcess), CloseHandle(pi.hThread), CloseHandle(to), CloseHandle(from);
}

int main(int argc, char **argv) {
    QueryPerformanceFrequency(&hz);
    if (argc > 1) return child();
    in_turn(FALSE);
    in_turn(TRUE);
    shared();
    all_at_once();
    locks();
    edges();
    other_program();
    say("guest: sync %s", bad ? "FAILED" : "all ok");
    say("guest: done");
    return bad != 0;
}
