// The same tests with the Mac running Valve's libraries itself. native <library>... -- <arguments>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <dlfcn.h>
#include <sys/resource.h>
#include <unistd.h>
int test(int argc, char **argv);
uint64_t valve_symbol(const char *library, const char *name) { return uint64_t(dlsym(RTLD_DEFAULT, name + 1)); }
extern "C" uint64_t call(uint64_t at, uint64_t a, uint64_t b, uint64_t c, uint64_t d, uint64_t e) __asm("_valve_call");
uint64_t call(uint64_t at, uint64_t a, uint64_t b, uint64_t c, uint64_t d, uint64_t e) { return reinterpret_cast<uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t)>(at)(a, b, c, d, e); }
int main(int argc, char **argv) {
    int n = 1;
    for (; n < argc && strcmp(argv[n], "--"); n++) if (!dlopen(argv[n], RTLD_NOW | RTLD_GLOBAL)) fprintf(stderr, "%s", dlerror());
    const int r = test(argc - n - 1, argv + n + 1);
    rusage u; getrusage(RUSAGE_SELF, &u);
    printf("processor time %.0f ms\n", (u.ru_utime.tv_sec + u.ru_stime.tv_sec) * 1e3 + (u.ru_utime.tv_usec + u.ru_stime.tv_usec) / 1e3);
    fflush(nullptr); _exit(r);
}
