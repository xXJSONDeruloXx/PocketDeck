#include "pieces.h"
#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>
#include <vector>
#ifdef _WIN32
#include <windows.h>
#else
#include <sys/mman.h>
#endif

#define LIBRARY(p) \
    extern "C" { extern const uint8_t p##first[], p##end[]; extern const uint32_t p##table[]; \
    void p##other(); void p##resume(); void p##enter(uint64_t, uint64_t, void *); }
LIBRARY(p32_)
LIBRARY(p64_)
extern "C" {
uint64_t pieces_arena, pieces_shift; // read by the pieces
void pieces_other(pieces::State *s, void *cell);
}

namespace pieces {
struct Cell { const void *piece; uint64_t number; };
constexpr unsigned kArenaBits = 29;
constexpr uint64_t kArena = 1ull << kArenaBits;
constexpr unsigned kLongest = 6;
constexpr uint64_t kPage = 4096;
constexpr uint32_t kPlain = 1u << 31; // in an offset: the piece has no use for a number
static const uint8_t *first, *end;
static void *other, *resume;
static void (*in)(uint64_t, uint64_t, void *);
static unsigned position; // the register with it
static std::atomic<uint64_t> othersRun, wordsSeen, wordsJoined;

// From two numbers to a piece. Never changes once built.
struct Map {
    struct Entry { uint32_t a, b, offset, id; };
    std::vector<Entry> all;
    uint32_t mask = 0;
    static uint32_t hash(uint32_t a, uint32_t b) { const uint64_t h = (uint64_t(a) << 32 | b) * 0x9E3779B97F4A7C15ull; return uint32_t(h >> 32); }
    void size(size_t n) { size_t s = 16; while (s < n * 2) s *= 2; all.assign(s, {}); mask = uint32_t(s - 1); }
    void add(const Entry &e) { uint32_t i = hash(e.a, e.b) & mask; while (all[i].id) i = (i + 1) & mask; all[i] = e; }
    const Entry *find(uint32_t a, uint32_t b) const {
        for (uint32_t i = hash(a, b) & mask; all[i].id; i = (i + 1) & mask) if (all[i].a == a && all[i].b == b) return &all[i];
        return nullptr;
    }
};
static Map singles, sequences;
static const uint32_t *marks;
static size_t markCount;

static uint64_t ones(unsigned n) { return n >= 64 ? ~0ull : (1ull << n) - 1; }
static int64_t extend(uint64_t v, unsigned bits) { return int64_t(v << (64 - bits)) >> (64 - bits); }
static uint64_t logic(unsigned n, unsigned immr, unsigned imms) {
    const unsigned length = 31 - __builtin_clz((n << 6 | (~imms & 63)) | 1), size = 1u << length, r = immr & (size - 1), s = imms & (size - 1);
    uint64_t e = ones(s + 1);
    if (r) e = (e >> r | e << (size - r)) & ones(size);
    for (unsigned z = size; z < 64; z *= 2) e |= e << z;
    return e;
}
static Cell *cellOf(uint64_t code) { return reinterpret_cast<Cell *>(code * 4 + pieces_shift); }
static uint64_t codeOf(const void *cell) { return (reinterpret_cast<uint64_t>(cell) - pieces_shift) / 4; }

// The word without its number, as key() in gen.py, and the number.
static uint32_t split(uint32_t w, uint64_t pc, uint64_t &number) {
    const auto to = [&](uint64_t v, unsigned bits) { return reinterpret_cast<uint64_t>(cellOf(pc + uint64_t(extend(v, bits)) * 4)); };
    number = 0;
    if ((w & 0x7c000000) == 0x14000000) { number = to(w & 0x3ffffff, 26); return w & 0xfc000000; }
    if ((w & 0xff000000) == 0x54000000) { number = to(w >> 5 & 0x7ffff, 19); return w & 0xff00000f; }
    if ((w & 0x7e000000) == 0x34000000) { number = to(w >> 5 & 0x7ffff, 19); return w & 0xff00001f; }
    if ((w & 0x7e000000) == 0x36000000) { number = to(w >> 5 & 0x3fff, 14); return w & 0xfff8001f; }
    if ((w & 0x1f000000) == 0x10000000) {
        const uint64_t v = uint64_t(extend((w >> 5 & 0x7ffff) << 2 | (w >> 29 & 3), 21));
        number = w >> 31 ? (pc & ~4095ull) + (v << 12) : pc + v;
        return 0x10000000 | (w & 31);
    }
    if ((w & 0x1f800000) == 0x12800000 && ((w >> 29 & 3) == 0 || (w >> 29 & 3) == 2)) {
        number = uint64_t(w >> 5 & 0xffff) << (w >> 21 & 3) * 16;
        if (!(w >> 29 & 3)) number = ~number;
        if (!(w >> 31)) number = uint32_t(number);
        return 0x10000000 | (w & 31);
    }
    if ((w & 0x7f800000) == 0x72800000) { number = w >> 5 & 0xffff; return w & 0xffe0001f; }
    if ((w & 0x1f800000) == 0x11000000) { number = uint64_t(w >> 10 & 4095) << (w >> 22 & 1 ? 12 : 0); return w & 0xff8003ff; }
    if ((w & 0x1f800000) == 0x12000000 && !((w & 31) == 31 && (w >> 29 & 3) != 3)) {
        number = logic(w >> 22 & 1, w >> 16 & 63, w >> 10 & 63);
        if (!(w >> 31)) number = uint32_t(number);
        return w & 0xff8003ff;
    }
    if ((w & 0x3b000000) == 0x39000000) {
        const unsigned size = (w >> 26 & 1) && (w >> 23 & 1) ? 4 : w >> 30;
        number = uint64_t(w >> 10 & 4095) << size;
        return w & 0xffc003ff;
    }
    if ((w & 0x3b200c00) == 0x38000000 || (w & 0x3f200c00) == 0x19000000) { number = uint64_t(extend(w >> 12 & 511, 9)); return w & 0xffe003ff; }
    if ((w & 0x3b800000) == 0x29000000) {
        const unsigned size = w >> 26 & 1 ? 2 + (w >> 30) : 2 + (w >> 31);
        number = uint64_t(extend(w >> 15 & 127, 7)) << size;
        return w & 0xffc07fff;
    }
    if ((w & 0x3b000000) == 0x18000000) { number = pc + uint64_t(extend(w >> 5 & 0x7ffff, 19)) * 4; return w & 0xff00001f; }
    return w;
}

static std::mutex memory;
static std::map<uint64_t, size_t> unused; // parts of the arena
static bool commit(uint64_t at, size_t size) {
#ifdef _WIN32
    return VirtualAlloc(reinterpret_cast<void *>(at), size, MEM_COMMIT, PAGE_READWRITE);
#else
    return !mprotect(reinterpret_cast<void *>(at), size, PROT_READ | PROT_WRITE);
#endif
}
static uint64_t reserve(size_t size, size_t align) {
#ifdef _WIN32
    const uint64_t at = uint64_t(VirtualAlloc(nullptr, size + align, MEM_RESERVE, PAGE_READWRITE));
    return at ? (at + align - 1) & ~uint64_t(align - 1) : 0;
#else
    void *p = mmap(nullptr, size + align, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    return p == MAP_FAILED ? 0 : (uint64_t(p) + align - 1) & ~uint64_t(align - 1);
#endif
}

bool start(bool is64) {
    const uint32_t *t;
#define TAKE(p) first = p##first, end = p##end, t = p##table, other = reinterpret_cast<void *>(p##other), resume = reinterpret_cast<void *>(p##resume), in = p##enter
    if (is64) TAKE(p64_); else TAKE(p32_);
    position = is64 ? 23 : 29;
    if (static_cast<const uint8_t *>(other) - first != t[3]) return false; // gen.py counted wrong
    const uint32_t *row = t + 4;
    singles.size(t[0]);
    for (uint32_t i = 0; i < t[0]; i++, row += 4) singles.add({row[0], 0, row[1] | (row[3] ? 0 : kPlain), row[2]});
    sequences.size(t[1]);
    for (uint32_t i = 0; i < t[1]; i++, row += 4) sequences.add({row[0], row[1], row[2], row[3]});
    marks = row;
    markCount = t[2];
    const uint64_t arena = reserve(kArena, kArena), cells = arena ? reserve(kArena * 4, 1 << 16) : 0;
    if (!cells) return false;
    pieces_shift = cells - arena * 4;
    pieces_arena = arena;
    unused[arena] = kArena;
    return true;
}
bool active() { return pieces_arena; }
bool contains(uint64_t at) { return at - pieces_arena < kArena; }

void *allocate(size_t size) {
    size = (size + 0xffff) & ~size_t(0xffff);
    std::lock_guard g(memory);
    for (auto it = unused.begin(); it != unused.end(); ++it) {
        if (it->second < size) continue;
        const uint64_t at = it->first;
        const size_t left = it->second - size;
        if (!commit(at, size) || !commit(uint64_t(cellOf(at)), size * 4)) return nullptr;
        unused.erase(it);
        if (left) unused[at + size] = left;
        return reinterpret_cast<void *>(at);
    }
    return nullptr;
}
void release(void *p, size_t size) {
    size = (size + 0xffff) & ~size_t(0xffff);
    uint64_t at = uint64_t(p);
    std::lock_guard g(memory);
#ifdef _WIN32
    VirtualFree(p, size, MEM_DECOMMIT);
    VirtualFree(cellOf(at), size * 4, MEM_DECOMMIT);
#else
    for (auto [a, n] : {std::pair {at, size}, std::pair {uint64_t(cellOf(at)), size * 4}}) mmap(reinterpret_cast<void *>(a), n, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE | MAP_FIXED, -1, 0);
#endif
    auto next = unused.lower_bound(at);
    if (next != unused.end() && next->first == at + size) { size += next->second; next = unused.erase(next); }
    if (next != unused.begin()) {
        auto before = std::prev(next);
        if (before->first + before->second == at) { before->second += size; return; }
    }
    unused[at] = size;
}

static void set(Cell *c, const void *piece, uint64_t number) {
    std::atomic_ref(c->number).store(number, std::memory_order_relaxed);
    std::atomic_ref(c->piece).store(piece, std::memory_order_release);
}
void changed(const void *at, size_t size) {
    const uint64_t begin = uint64_t(at) & ~3ull, stop = uint64_t(at) + size;
#ifdef __linux__
    if (const char *to = getenv("PIECES_DUMP")) { // for gen.py
        static FILE *f = fopen(to, "ab");
        const uint32_t none = 0;
        fwrite(at, 1, size & ~size_t(3), f);
        fwrite(&none, 4, 1, f);
        fflush(f);
    }
#endif
    if (!contains(begin)) return;
    // The words before new ones may join them. No sequence goes from one page to the next, which may not be there.
    for (uint64_t page = begin & ~uint64_t(kPage - 1); page < stop; page += kPage) {
        const uint64_t from = std::max(page, begin - 4 * (kLongest - 1)), to = std::min(page + kPage, stop);
        const size_t n = (to - from + 3) / 4;
        const Map::Entry *found[kPage / 4];
        const auto *w = reinterpret_cast<const uint32_t *>(from);
        uint64_t joined = 0;
        for (size_t i = n; i--;) {
            uint64_t number;
            const uint64_t pc = from + i * 4;
            found[i] = singles.find(split(w[i], pc, number), 0);
            if (number && found[i] && found[i]->offset & kPlain) found[i] = nullptr;
            const Map::Entry *best = found[i], *e = best;
            for (size_t k = i + 1; e && k < n && found[k]; k++) {
                e = sequences.find(e->id, found[k]->id);
                if (e) best = e;
            }
            joined += best != found[i];
            if (pc < begin && !best) continue; // may not be code yet
            set(cellOf(pc), best ? first + (best->offset & ~kPlain) : other, number);
        }
        wordsSeen += n;
        wordsJoined += joined;
    }
}

void enter(uint64_t code, uint64_t x0, uint64_t x1) { in(x0, x1, cellOf(code)); }

bool toCode(uint64_t &pc, const uint64_t *x) {
    if (pc < uint64_t(first) || pc >= uint64_t(end)) return false;
    const uint64_t cell = x[position], at = pc - uint64_t(first);
    // The last mark at or before it, and how many of its piece's instructions lie before.
    size_t low = 0, high = markCount;
    while (high - low > 1) { const size_t m = (low + high) / 2; (marks[m] & ~3u) <= at ? low = m : high = m; }
    size_t start = low;
    while (!(marks[start] & 1)) start--;
    pc = codeOf(reinterpret_cast<void *>(cell)) + (low - start) * 4;
    return true;
}
void toPiece(uint64_t &pc, uint64_t *x) {
    if (!contains(pc)) return;
    x[position] = uint64_t(cellOf(pc));
    pc = uint64_t(resume);
}
Counts counts() { return {wordsSeen, othersRun, wordsJoined}; }

#ifdef PIECES_VIXL
void simulate(State *s, uint64_t pc);
#endif
}

void pieces_other(pieces::State *s, void *cell) {
    const uint64_t pc = pieces::codeOf(cell);
    pieces::othersRun++;
#ifdef PIECES_VIXL
    pieces::simulate(s, pc);
#else
    fprintf(stderr, "no piece for %08x\n", *reinterpret_cast<uint32_t *>(pc));
    abort();
#endif
}
