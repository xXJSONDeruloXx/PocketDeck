// Calls functions of Valve's client natively and from pieces with the same memory, and compares. <list of leaves.py> <part> <parts>
#include "pieces.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dlfcn.h>
#include <mach-o/dyld.h>
#include <malloc/malloc.h>
#include <pthread.h>
#include <random>
#include <setjmp.h>
#include <signal.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>
extern "C" uint64_t call(uint64_t at, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) __asm("_valve_call");
extern "C" uint64_t valve_same(uint64_t at, const uint64_t *x, const void *v, uint64_t pieces);
uint64_t valve_symbol(const char *library, const char *name);
static sigjmp_buf back;
static volatile sig_atomic_t in;
extern "C" void valve_enter();
static void fault(int n, siginfo_t *, void *c) {
    auto &s = static_cast<ucontext_t *>(c)->uc_mcontext->__ss;
    if (pieces::contains(s.__pc)) { s.__x[17] = s.__pc; s.__pc = uint64_t(valve_enter); return; } // a callback
    if (in) siglongjmp(back, n); _exit(9); }
int test(int argc, char **argv) {
    void *h = dlopen("./steamclient.dylib", RTLD_NOW);
    if (!h) { printf("%s\n", dlerror()); return 1; }
    const uint64_t factory = uint64_t(dlsym(h, "CreateInterface"));
    Dl_info d; dladdr(reinterpret_cast<void *>(factory), &d);
    const uint64_t native = uint64_t(d.dli_fbase), ours = valve_symbol("steamclient.dylib", "_CreateInterface") - (factory - native);
    static uint8_t other[1 << 17];
    stack_t s = {other, sizeof other, 0}; sigaltstack(&s, nullptr);
    struct sigaction a = {}; a.sa_sigaction = fault, a.sa_flags = SA_SIGINFO | SA_ONSTACK | SA_NODEFER;
    for (int n : {SIGBUS, SIGSEGV, SIGILL, SIGTRAP, SIGFPE, SIGABRT, SIGALRM}) sigaction(n, &a, nullptr);
    pieces::say = [](const char *) {};
    std::vector<uint64_t> list(1 << 19);
    FILE *f = fopen(argv[0], "rb"); list.resize(fread(list.data(), 8, list.size(), f));
    const size_t part = atol(argv[1]), parts = atol(argv[2]);
    constexpr size_t kOne = 8192, kAll = kOne * 6;
    auto *m = static_cast<uint8_t *>(aligned_alloc(16384, 65536));
    std::vector<uint8_t> begin(kAll), after(kAll);
    std::mt19937_64 r(5);
    long done = 0, ran = 0, bad = 0, one = 0;
    for (size_t i = part * 2; i + 1 < list.size(); i += parts * 2) {
    fflush(stdout);
    done++;
    if (const pid_t child = fork()) { int st = 0; waitpid(child, &st, 0); if (st == 0) ran++; else if (WIFEXITED(st) && WEXITSTATUS(st) == 7) bad++; else one++; continue; }
    bool wrong = false;
    for (int shape = 0; shape < 4; shape++) {
        for (size_t k = 0; k < kAll; k += 8) { uint64_t v = r(); memcpy(&begin[k], &v, 8); }
        uint64_t x[18]; for (int k = 0; k < 18; k++) x[k] = r() % 4096;
        alignas(16) uint64_t v[64]; for (auto &e : v) e = r();
        for (int k = 0; k < 5; k++) x[k] = uint64_t(m + k * kOne + 2048);
        if (shape == 1) x[2] = 4; if (shape == 2) x[2] = 256; if (shape == 3) x[1] = 64, x[3] = 5;
        uint64_t got[2] = {}; int sig[2];
        void *side = pthread_getspecific(502);
        for (int way = 0; way < 2; way++) {
            memcpy(m, begin.data(), kAll);
            itimerval t = {{0, 0}, {0, 100000}}, off = {};
            in = 1;
            if (!(sig[way] = sigsetjmp(back, 1))) { setitimer(ITIMER_REAL, &t, nullptr); const uint64_t at = (way ? ours : native) + list[i];
                got[way] = valve_same(at, x, v, way); }
            in = 0;
            setitimer(ITIMER_REAL, &off, nullptr);
            pthread_setspecific(502, side);
            if (!way) memcpy(after.data(), m, kAll);
        }
        if (sig[0] || sig[1]) { if (!sig[0] != !sig[1] && sig[0] != SIGALRM && sig[1] != SIGALRM) { wrong = true; printf("%llx %llu shape %d: signal %d natively, %d from pieces\n", list[i], list[i + 1], shape, sig[0], sig[1]); } continue; }
        size_t k = 0;
        const auto same = [&](size_t at) { uint64_t p, n; for (size_t o = at < 7 ? 0 : at - 7; o <= at && o + 8 <= kAll; o++) { memcpy(&p, m + o, 8), memcpy(&n, &after[o], 8); if (p - ours == n - native && p - ours < 0x2000000) return true; if (p >> 32 && n >> 32 && malloc_size(reinterpret_cast<void *>(p)) && malloc_size(reinterpret_cast<void *>(n))) return true; } return false; };
        while (k < kAll && (m[k] == after[k] || same(k))) k++;
        if (k < kAll) wrong = true, printf("%llx %llu shape %d: memory of argument %zu at %+ld\n", list[i], list[i + 1], shape, k / kOne, long(k % kOne) - 2048);
    }
    fflush(stdout);
    _exit(wrong ? 7 : 0);
    }
    printf("%ld functions, %ld the same, %ld not, %ld ended\n", done, ran, bad, one);
    return 0;
}
