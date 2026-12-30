// A Windows program that uses what games need from the CPU module. Prints "ok" or "FAILED" for each part.
// i686-w64-mingw32-clang -O1 guest.c -o guest32.exe -luser32
#include <windows.h>
#include <math.h>
#include <setjmp.h>
#include <stdio.h>
#ifdef _WIN64
#define HERE Rip
#define STACK Rsp
#else
#define HERE Eip
#define STACK Esp
#endif

static double ms(void) {
    LARGE_INTEGER t, f;
    QueryPerformanceCounter(&t);
    QueryPerformanceFrequency(&f);
    return t.QuadPart * 1000.0 / f.QuadPart;
}
static void result(const char *name, int good) {
    printf("guest: %-22s %s\n", name, good ? "ok" : "FAILED");
    fflush(stdout);
}

static volatile LONG counter;
static CRITICAL_SECTION section;
static int inside;
static DWORD WINAPI worker(void *arg) {
    volatile int *mine = VirtualAlloc(NULL, 65536, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    for (int i = 0; i < 2000; i++) {
        InterlockedIncrement(&counter);
        EnterCriticalSection(&section);
        inside++;
        LeaveCriticalSection(&section);
        mine[i] = i;
    }
    int good = 1;
    for (int i = 0; i < 2000; i++) good &= mine[i] == i;
    VirtualFree((void *)mine, 0, MEM_RELEASE);
    return good ? (DWORD)(ULONG_PTR)arg : 0;
}
static int threads(void) {
    HANDLE t[4];
    InitializeCriticalSection(&section);
    for (int i = 0; i < 4; i++) t[i] = CreateThread(NULL, 0, worker, (void *)(ULONG_PTR)(i + 1), 0, NULL);
    WaitForMultipleObjects(4, t, TRUE, 30000);
    int good = counter == 8000 && inside == 8000;
    for (int i = 0; i < 4; i++) { DWORD code = 0; GetExitCodeThread(t[i], &code); good &= code == (DWORD)i + 1; CloseHandle(t[i]); }
    return good;
}

static int verbose = 1;
static jmp_buf back;
static DWORD code_seen;
static ULONG_PTR address_seen;
static LONG CALLBACK handler(EXCEPTION_POINTERS *e) {
    code_seen = e->ExceptionRecord->ExceptionCode;
    if (verbose) printf("guest: handler: code %08lx flags %lx at %p, %lu parameters, eip %08lx esp %08lx, context flags %lx, record %p context %p%c", code_seen,
        e->ExceptionRecord->ExceptionFlags, e->ExceptionRecord->ExceptionAddress, e->ExceptionRecord->NumberParameters, (DWORD)e->ContextRecord->HERE, (DWORD)e->ContextRecord->STACK,
        e->ContextRecord->ContextFlags, (void *)e->ExceptionRecord, (void *)e->ContextRecord, 10);
    fflush(stdout);
    address_seen = e->ExceptionRecord->NumberParameters > 1 ? e->ExceptionRecord->ExceptionInformation[1] : 0;
    if (code_seen == EXCEPTION_BREAKPOINT) { e->ContextRecord->HERE++; return EXCEPTION_CONTINUE_EXECUTION; }
    longjmp(back, 1);
}
static int exceptions(void) {
    void *h = AddVectoredExceptionHandler(1, handler);
    int good = 1;
    __asm__ volatile("int3");
    good &= code_seen == EXCEPTION_BREAKPOINT;
    code_seen = 0;
    if (!setjmp(back)) { volatile int zero = 0; volatile int x = 5 / zero; (void)x; good = 0; }
    good &= code_seen == EXCEPTION_INT_DIVIDE_BY_ZERO;
    RemoveVectoredExceptionHandler(h);
    return good;
}
static int bad_access(void) { // fails: the web CPU reads zeros where no memory is, and drops writes to it
    void *h = AddVectoredExceptionHandler(1, handler);
    code_seen = 0;
    if (!setjmp(back)) { *(volatile int *)0x10 = 1; GetTickCount(); Sleep(0); }
    int good = code_seen == EXCEPTION_ACCESS_VIOLATION && address_seen == 0x10;
    RemoveVectoredExceptionHandler(h);
    return good;
}

static int bad_jump(void) {
    void *h = AddVectoredExceptionHandler(1, handler);
    void (*volatile nowhere)(void) = NULL;
    code_seen = 0;
    if (!setjmp(back)) nowhere();
    int good = code_seen == EXCEPTION_ACCESS_VIOLATION && address_seen == 0;
    RemoveVectoredExceptionHandler(h);
    return good;
}

static int shared_memory(void) { // two views of one section: each shows what was written through the other, by the program or by Windows
    enum { SIZE = 1 << 20 };
    HANDLE m = CreateFileMappingA(INVALID_HANDLE_VALUE, NULL, PAGE_READWRITE, 0, SIZE, NULL);
    volatile int *a = MapViewOfFile(m, FILE_MAP_WRITE, 0, 0, 0), *b = MapViewOfFile(m, FILE_MAP_WRITE, 0, 0, 0);
    int good = m && a && b && a != b;
    char path[MAX_PATH];
    GetTempPathA(sizeof path - 20, path);
    strcat(path, "shared.bin");
    HANDLE f = CreateFileA(path, GENERIC_READ | GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_FLAG_DELETE_ON_CLOSE, NULL);
    for (int i = 0; good && i < 200; i++) {
        const int at = (i * 7919) % (SIZE / 4 - 64), back = (i * 104729 + 5000) % (SIZE / 4 - 64);
        DWORD n = 0;
        a[at] = i + 1;
        GetTickCount();
        SwitchToThread();
        good &= b[at] == i + 1;
        SetFilePointer(f, 0, NULL, FILE_BEGIN);
        int v[4] = {i, i * 3, -i, 77};
        good &= WriteFile(f, v, sizeof v, &n, NULL) && n == sizeof v;
        SetFilePointer(f, 0, NULL, FILE_BEGIN);
        good &= ReadFile(f, (void *)(b + back), sizeof v, &n, NULL) && n == sizeof v;
        good &= a[back + 1] == i * 3 && a[back + 3] == 77 && b[back + 2] == -i;
        if (i % 40 == 39) Sleep(1);
    }
    CloseHandle(f);
    good &= UnmapViewOfFile((void *)a) && UnmapViewOfFile((void *)b) && CloseHandle(m);
    return good;
}

static int rewritten(void) { // Windows writes to the same page far more often than any guard against endless faults allows
    char path[MAX_PATH];
    GetTempPathA(sizeof path - 20, path);
    WIN32_FIND_DATAA *d = VirtualAlloc(NULL, 65536, MEM_COMMIT, PAGE_READWRITE);
    int good = 1;
    for (int i = 0; i < 200; i++) {
        d->cFileName[0] = 0;
        HANDLE h = FindFirstFileA("C:\\windows", d);
        good &= h != INVALID_HANDLE_VALUE && !lstrcmpiA(d->cFileName, "windows");
        FindClose(h);
        for (int k = 0; k < 24; k++) SwitchToThread(); // until the page is watched again
    }
    VirtualFree(d, 0, MEM_RELEASE);
    return good;
}

static LRESULT CALLBACK procedure(HWND w, UINT m, WPARAM a, LPARAM b) {
    if (m == WM_USER + 1) return a * 3 + b;
    return DefWindowProcA(w, m, a, b);
}
static int callbacks(void) { // Windows calls the program, which calls Windows
    WNDCLASSA c = {.lpfnWndProc = procedure, .hInstance = GetModuleHandleA(NULL), .lpszClassName = "guest"};
    RegisterClassA(&c);
    HWND w = CreateWindowA("guest", "guest", 0, 0, 0, 10, 10, HWND_MESSAGE, NULL, c.hInstance, NULL);
    int good = w != NULL;
    for (int i = 0; i < 100; i++) good &= SendMessageA(w, WM_USER + 1, i, 7) == i * 3 + 7;
    DestroyWindow(w);
    return good;
}

static int changing_code(void) {
    unsigned char *p = VirtualAlloc(NULL, 4096, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    int good = 1;
    for (int i = 0; i < 50; i++) { // mov eax, i; ret, without a flush, which x86 does not need
        p[0] = 0xb8;
        *(int *)(p + 1) = i * 1000;
        p[5] = 0xc3;
        good &= ((int (*)(void))p)() == i * 1000;
    }
    DWORD old;
    VirtualProtect(p, 4096, PAGE_EXECUTE_READ, &old);
    good &= ((int (*)(void))p)() == 49000;
    VirtualProtect(p, 4096, PAGE_READWRITE, &old);
    *(int *)(p + 1) = 77;
    VirtualProtect(p, 4096, PAGE_EXECUTE_READ, &old);
    good &= ((int (*)(void))p)() == 77;
    return good;
}

static int files(void) {
    char path[MAX_PATH], *big = malloc(300000), *again = malloc(300000);
    GetTempPathA(sizeof path, path);
    strcat(path, "guest.bin");
    for (int i = 0; i < 300000; i++) big[i] = (char)(i * 7);
    DWORD n = 0;
    HANDLE f = CreateFileA(path, GENERIC_READ | GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
    int good = WriteFile(f, big, 300000, &n, NULL) && n == 300000;
    memset(again, 1, 300000); // so that the reads go to pages that are in use on both sides
    SetFilePointer(f, 0, NULL, FILE_BEGIN);
    good &= ReadFile(f, again, 300000, &n, NULL) && n == 300000 && !memcmp(big, again, 300000);
    HANDLE m = CreateFileMappingA(f, NULL, PAGE_READONLY, 0, 0, NULL);
    char *v = MapViewOfFile(m, FILE_MAP_READ, 0, 0, 0);
    good &= v && !memcmp(big, v, 300000);
    UnmapViewOfFile(v);
    CloseHandle(m);
    CloseHandle(f);
    DeleteFileA(path);
    return good;
}
static int __attribute__((noinline)) deep(int n) { volatile char pad[2000]; pad[0] = (char)n; return n ? deep(n - 1) + pad[0] - (char)n + 1 : 0; }
static int clock_moves(void) { // without a system call in the loop
    DWORD from = GetTickCount();
    double until = ms() + 3000;
    while (GetTickCount() == from && ms() < until) {}
    return GetTickCount() != from;
}

#include "decoder.h"
static void speed(void) {
    double t = ms();
    unsigned x = 1;
    for (int i = 0; i < 50000000; i++) x = x * 1664525 + 1013904223;
    double integers = ms() - t;
    t = ms();
    double s = 0;
    for (int i = 1; i < 10000000; i++) s += sqrt(i) / (i + 1.0);
    double floats = ms() - t;
    static float a[1 << 18], b[1 << 18];
    t = ms();
    for (int r = 0; r < 60; r++) for (int i = 0; i < 1 << 18; i++) a[i] = a[i] * 0.5f + b[i] + r;
    double memory = ms() - t;
    static Decoder d;
    static unsigned char in[1024];
    unsigned y = 1, sum = 0;
    for (int i = 0; i < 1024; i++) { y = y * 1664525 + 1013904223; in[i] = y >> 24; }
    double decoder[4];
    for (int i = 0; i < 4; i++) { t = ms(); sum += decode(&d, in, 2000000); decoder[i] = ms() - t; }
    t = ms();
    for (int i = 0; i < 5000; i++) SetEvent((HANDLE)NULL);
    double calls = (ms() - t) / 5;
    printf("guest: speed: integers %.0f ms, floats %.0f ms, memory %.0f ms, decoder %.0f %.0f %.0f %.0f ms, system call %.1f us (%u %.3f %.1f)\n", integers, floats, memory, decoder[0], decoder[1], decoder[2], decoder[3], calls, x + sum, s, a[5]);
    fflush(stdout);
}

int main(int argc, char **argv) {
    printf("guest: started, %d-bit, %d processors\n", (int)sizeof(void *) * 8, (int)GetActiveProcessorCount(0));
    fflush(stdout);
    if (argc > 1 && !strcmp(argv[1], "crash")) { void (*volatile nowhere)(void) = NULL; nowhere(); }
    if (argc > 1 && !strcmp(argv[1], "jump")) { result("bad jump", bad_jump()); return 0; }
    result("deep stack", deep(300) == 300);
    result("files", files());
    result("changing code", changing_code());
    result("callbacks", callbacks());
    result("threads", threads());
    result("shared memory", shared_memory());
    result("rewritten memory", rewritten());
    result("exceptions", exceptions());
    result("bad jump", bad_jump());
    result("clock", clock_moves());
    speed();
    if (argc > 1) result("bad access", bad_access());
    printf("guest: done\n");
    fflush(stdout);
    return 0;
}
