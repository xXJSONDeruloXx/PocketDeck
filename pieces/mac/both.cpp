// Runs each word twice, on the processor itself and from pieces, and compares registers, flags and memory. both <words file> <part> <parts>
#include "pieces.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <libkern/OSCacheControl.h>
#include <pthread.h>
#include <random>
#include <set>
#include <setjmp.h>
#include <signal.h>
#include <sys/mman.h>
#include <string>
#include <unistd.h>
#include <vector>
struct State { uint64_t x[31], sp, flags, pad; uint8_t v[32][16]; };
static_assert(offsetof(State, v) == 272);
extern "C" { void both_native(State *, void *); void both_native_end(); void both_piece(State *, uint64_t cell); void both_piece_end(); extern State *both_state; }
static sigjmp_buf back;
static volatile sig_atomic_t in;
static void fault(int n, siginfo_t *, void *) { if (in) siglongjmp(back, n); { char t[60]; const int k = snprintf(t, sizeof t, "signal %d outside a run\n", n); write(1, t, k); _exit(9); } }
constexpr size_t kMemory = 1 << 17;
int main(int argc, char **argv) {
    for (pthread_key_t k = 0, made[512], n = 0;;) { pthread_key_create(&k, nullptr); if (k < 500) made[n++] = k; if (k == 502) { while (n) pthread_key_delete(made[--n]); break; } if (k > 502) return 1; }
    alarm(60);
    static uint8_t other[1 << 17];
    stack_t s = {other, sizeof other, 0};
    sigaltstack(&s, nullptr);
    struct sigaction a = {};
    a.sa_sigaction = fault, a.sa_flags = SA_SIGINFO | SA_ONSTACK | SA_NODEFER;
    for (int n : {SIGBUS, SIGSEGV, SIGILL, SIGTRAP, SIGFPE, SIGABRT}) sigaction(n, &a, nullptr);
    pieces::say = [](const char *) {};
    if (!pieces::start(true)) return 1;
    std::set<uint32_t> words;
    FILE *f = fopen(argv[1], "rb");
    for (std::vector<uint32_t> b(1 << 20); size_t n = fread(b.data(), 4, b.size(), f);) words.insert(b.begin(), b.begin() + n);
    auto *guest = static_cast<uint32_t *>(pieces::allocate(1 << 16));
    auto *native = static_cast<uint32_t *>(mmap(nullptr, 1 << 16, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_ANON | MAP_PRIVATE | MAP_JIT, -1, 0));
    auto *memory = static_cast<uint8_t *>(mmap(nullptr, kMemory, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE, -1, 0));
    std::vector<uint8_t> first(8192), after(8192);
    std::mt19937_64 r(1);
    long same = 0, both = 0, bad = 0, one = 0, jumps = 0;
    std::set<uint32_t> said, none;
    const long part = argc > 2 ? atol(argv[2]) : 0, parts = argc > 3 ? atol(argv[3]) : 1;
    long at = 0;
    for (uint32_t w : words) {
        if (at++ % parts != part) continue;
        if ((w & 0x1c000000) == 0x14000000 && w >> 24 != 0xd5) { jumps++; continue; }
        if (!w || (w & 0x1f000000) == 0x10000000 || (w & 0x3b000000) == 0x18000000 || w >> 16 == 0 || (w & 0xfff00000) == 0xd5000000) continue; // where it stands matters, or no code
        State begin;
        // Registers are small numbers or addresses in the middle of the memory
        for (int turn = 0; turn < 2; turn++) {
            uint8_t *middle = memory + kMemory / 2;
            for (auto &x : begin.x) x = turn ? r() >> (r() & 63) : uint64_t(middle + (int64_t(r() % 256) - 128) * 16);
            if (turn) for (int i = 5; i < 10; i++) { const unsigned n = w >> 5 & 31; if (n < 31) begin.x[n] = uint64_t(middle + (r() % 128) * 16); } // a base, and small numbers beside it
            if (turn) { const unsigned m = w >> 16 & 31; if (m < 31 && m != (w >> 5 & 31)) begin.x[m] = r() % 64; }
            begin.sp = uint64_t(middle);
            begin.flags = (r() & 15) << 28;
            for (auto &v : begin.v) for (int i = 0; i < 16; i += 8) { double d = double(int64_t(r() % 2000) - 1000) / 8; uint64_t n = r(); memcpy(v + i, r() & 1 ? static_cast<void *>(&d) : &n, 8); }
            // On the processor
            pthread_jit_write_protect_np(0);
            native[0] = 0x58000000 | 8 << 5;           // ldr x0, its own
            native[1] = w;
            native[2] = 0xf8110000 | 31 << 5;          // stur x0, [sp, #-240]
            native[3] = 0x58000000 | 7 << 5;           // ldr x0, the end
            native[4] = 0xd61f0000;                    // br x0
            memcpy(native + 8, &begin.x[0], 8);
            const uint64_t end = uint64_t(both_native_end);
            memcpy(native + 10, &end, 8);
            pthread_jit_write_protect_np(1);
            sys_icache_invalidate(native, 64);
            State n = begin, p = begin;
            const auto fill = [&] { for (size_t i = 0; i < kMemory; i += 8) if (i > kMemory / 2 - 16384 && i < kMemory / 2 + 40960) { const uint64_t v = i * 0x9E3779B97F4A7C15ull; memcpy(memory + i, &v, 8); } };
            static std::vector<uint8_t> was(kMemory);
            fill();
            int faultN = 0, faultP = 0;
            in = 1;
            if (!(faultN = sigsetjmp(back, 1))) both_native(&n, native);
            in = 0;
            memset(memory + kMemory / 2 - 256 - 0, 0, 0);
            memcpy(was.data(), memory, kMemory);
            fill();
            guest[0] = w;
            pieces::changed(guest, 4);
            auto *cell = reinterpret_cast<uint64_t *>(pieces::cell(uint64_t(guest)));
            cell[2] = uint64_t(both_piece_end), cell[3] = 0;
            in = 1;
            if (!(faultP = sigsetjmp(back, 1))) both_piece(&p, uint64_t(cell));
            in = 0;
            if (faultP == SIGABRT && !faultN) { static long k; k++; none.insert(w); break; }
            if (faultN || faultP) { one += !faultN != !faultP; if (!faultN != !faultP && said.size() < 60 && said.insert(w).second) printf("%08x: signal %d on the processor, %d from pieces\n", w, faultN, faultP); continue; }
            both++;
            n.x[18] = p.x[18] = 0;
            std::string text;
            char line[200];
            for (int i = 0; i < 31; i++) if (n.x[i] != p.x[i]) snprintf(line, sizeof line, " x%d %llx not %llx", i, p.x[i], n.x[i]), text += line;
            if (n.sp != p.sp) snprintf(line, sizeof line, " sp %llx not %llx", p.sp, n.sp), text += line;
            if ((n.flags ^ p.flags) >> 28 & 15) snprintf(line, sizeof line, " flags %llx not %llx", p.flags, n.flags), text += line;
            for (int i = 0; i < 32; i++) if (memcmp(n.v[i], p.v[i], 16)) snprintf(line, sizeof line, " v%d", i), text += line;
            // Below the stack pointer both leave something of their own: only from 128 bytes below it does a program count on it.
            for (size_t i = 0; i < kMemory; i += 8) if ((memory + i >= middle - 128 || memory + i < middle - 8192) && memcmp(memory + i, was.data() + i, 8)) { snprintf(line, sizeof line, " memory at sp%+ld", long(memory + i - middle)), text += line; break; }
            if (text.empty()) same++;
            else if (bad++ < 60) printf("%08x:%s\n", w, text.c_str());
        }
    }
    const auto c = pieces::counts();
    printf("%zu words: %ld runs, %ld the same, %ld not, %ld with a signal from one only; %ld jumps left out; %llu the slower way\n", words.size(), both, same, bad, one, jumps, c.chains);
    for (uint32_t w : none) printf("none %08x\n", w);
    fflush(stdout);
    _exit(bad != 0);
}
