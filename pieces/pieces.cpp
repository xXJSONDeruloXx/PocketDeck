#include "pieces.h"
#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>
#include <set>
#include <vector>
#ifdef _WIN32
#include <FEXCore/Utils/AllocatorHooks.h> // Windows' own headers too, as it needs them
#else
#include <sys/mman.h>
#endif

#define LIBRARY(p) \
    extern "C" { extern const uint8_t p##first[], p##end[]; extern const uint32_t p##table[]; \
    extern const uint8_t p##kinds[], p##kindsend[]; void p##other(); void p##resume(); void p##enter(uint64_t, uint64_t, void *); }
LIBRARY(p32_)
#ifndef _WIN32 // there only for 32-bit programs so far
LIBRARY(p64_)
#endif
extern "C" {
uint64_t pieces_arena, pieces_shift; // read by the pieces
void pieces_other(pieces::State *s, void *cell);
void pieces_run(void *block, const void *kind);
}

namespace pieces {
struct Cell { const void *piece; uint64_t number; };
constexpr unsigned kArenaBits = 28; // ARENA_BITS in gen.py
constexpr uint64_t kArena = 1ull << kArenaBits;
constexpr unsigned kLongest = 6;
constexpr uint64_t kPage = 4096;
constexpr uint32_t kPlain = 1u << 31; // in an offset: the piece has no use for a number
static const uint8_t *first, *kindsAt, *kindsEnd;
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
static Map singles, sequences, kinds;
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
    return ::VirtualAlloc(reinterpret_cast<void *>(at), size, MEM_COMMIT, PAGE_READWRITE);
#else
    return !mprotect(reinterpret_cast<void *>(at), size, PROT_READ | PROT_WRITE);
#endif
}
static uint64_t reserve(size_t size, size_t align) {
#ifdef _WIN32
    const uint64_t at = uint64_t(FEXCore::Allocator::VirtualAlloc(size + align, false, false)); // where no program of Windows has its own
    return at ? (at + align - 1) & ~uint64_t(align - 1) : 0;
#else
    void *p = mmap(nullptr, size + align, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    return p == MAP_FAILED ? 0 : (uint64_t(p) + align - 1) & ~uint64_t(align - 1);
#endif
}

bool start(bool is64) {
    const uint32_t *t;
#define TAKE(p) first = p##first, kindsAt = p##kinds, kindsEnd = p##kindsend, t = p##table, other = reinterpret_cast<void *>(p##other), resume = reinterpret_cast<void *>(p##resume), in = p##enter
#ifdef _WIN32
    if (is64) return false;
    TAKE(p32_);
#else
    if (is64) TAKE(p64_); else TAKE(p32_);
#endif
    position = is64 ? 23 : 29;
    if (static_cast<const uint8_t *>(other) - first != t[3] || kindsEnd - kindsAt != t[5]) return false; // gen.py counted wrong
    const uint32_t *row = t + 6;
    singles.size(t[0]);
    for (uint32_t i = 0; i < t[0]; i++, row += 4) singles.add({row[0], 0, row[1] | (row[3] ? 0 : kPlain), row[2]});
    sequences.size(t[1]);
    for (uint32_t i = 0; i < t[1]; i++, row += 4) sequences.add({row[0], row[1], row[2], row[3]});
    kinds.size(t[4]);
    for (uint32_t i = 0; i < t[4]; i++, row += 4) kinds.add({row[0], row[1], row[2], row[3]});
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
    ::VirtualFree(p, size, MEM_DECOMMIT);
    ::VirtualFree(cellOf(at), size * 4, MEM_DECOMMIT);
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

void (*say)(const char *);
bool dump;
static void tell(const uint32_t *w, size_t n) {
    char line[620];
    for (size_t i = 0; i < n; i += 60) {
        int at = snprintf(line, sizeof line, "code %llx:", static_cast<unsigned long long>(uint64_t(w + i)));
        for (size_t k = i; k < std::min(n, i + 60); k++) at += snprintf(line + at, sizeof line - at, " %08x", w[k]);
        say(line);
    }
}
static void missing(uint32_t w) {
    static std::mutex m;
    static std::set<uint32_t> said;
    std::lock_guard g(m);
    if (said.size() > 4000 || !said.insert(w).second) return;
    char line[40];
    snprintf(line, sizeof line, "no piece for %08x", w);
    say(line);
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
    if (dump) tell(reinterpret_cast<const uint32_t *>(begin), (stop - begin) / 4);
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
            if (!best && say && !dump) missing(w[i]);
            set(cellOf(pc), best ? first + (best->offset & ~kPlain) : other, number);
        }
        wordsSeen += n;
        wordsJoined += joined;
    }
}

void enter(uint64_t code, uint64_t x0, uint64_t x1) { in(x0, x1, cellOf(code)); }

// A word without a piece: the one instruction of its kind that there is has registers of its own, which get what is in the word's.
struct Block {
    uint64_t x[7]; // two for each of d, n and m, one for a
    Cell cell;     // with the number
    uint64_t nzcv;
    alignas(16) uint8_t v[13][16]; // four for each, one for a
    State *state;
    uint64_t pc;
};
static_assert(offsetof(Block, cell) == 56 && offsetof(Block, nzcv) == 72 && offsetof(Block, v) == 80);
static constexpr unsigned kField[] = {0, 5, 16, 10}, kOurs[] = {8, 12, 16, 20};
static const Map::Entry *kindOf(uint32_t k, unsigned &mask) {
    const bool constant = (k & 0xbe800000) == 0x0c800000 && (k >> 16 & 31) == 31; // by_constant() in kinds.py
    for (mask = 16; mask--;) {
        if (constant && mask & 4) continue;
        uint32_t w = k;
        for (unsigned f = 0; f < 4; f++) if (mask >> f & 1) w = (w & ~(31u << kField[f])) | kOurs[f] << kField[f];
        if (const auto *e = kinds.find(w, mask)) return e;
    }
    return nullptr;
}
static bool run(State *s, uint64_t pc) {
    Block b;
    uint32_t w = *reinterpret_cast<const uint32_t *>(pc);
    if ((w & 0xffc00000) == 0xf9800000 || (w & 0xffe00c00) == 0xf8800000 || (w & 0xffe00c00) == 0xf8a00800) return true; // prefetches
    // Those that move the base run as the ones that do not.
    uint64_t step = 0, before = 0;
    bool moves = false;
    if ((w & 0x3b200400) == 0x38000400) {
        moves = true;
        step = extend(w >> 12 & 511, 9);
        if (w >> 11 & 1) before = step;
        w &= ~0x1ffc00u;
    } else if ((w & 0x3a800000) == 0x28800000) {
        moves = true;
        step = uint64_t(extend(w >> 15 & 127, 7)) << (w >> 26 & 1 ? 2 + (w >> 30) : 2 + (w >> 31));
        if (w >> 24 & 1) before = step;
        w = (w & ~0x3f8000u & ~0x01800000u) | 0x01000000;
    } else if ((w & 0x3b800000) == 0x28000000) {
        w |= 0x01000000; // ldnp, stnp
    }
    // A comparison with a small number as one with a register
    const bool small = (w & 0x3fe00c00) == 0x3a400800;
    if (small) w &= ~0x800u;
    const uint32_t k = split(w, pc, b.cell.number);
    if (moves) b.cell.number = before;
    unsigned mask;
    const auto *e = kindOf(k, mask);
    if (!e) return false;
    b.cell.piece = nullptr;
    b.nzcv = s->nzcv;
    b.state = s;
    b.pc = pc;
    const auto each = [&](auto x, auto v) {
        for (unsigned f = 0; f < 4; f++) {
            const unsigned r = k >> kField[f] & 31;
            for (unsigned i = 0; i < (f == 3 ? 1 : 2); i++) x(b.x[f * 2 + i], !(mask >> f & 1) || r + i > 31 || (r + i == 31 && (i || !(e->id >> (f + 1) & 1))) ? nullptr : r + i == 31 ? &s->sp : &s->x[r + i]);
            for (unsigned i = 0; i < (f == 3 ? 1 : 4); i++) v(b.v[f * 4 + i], mask >> f & 1 ? s->v[(r + i) & 31] : nullptr);
        }
    };
    each([](uint64_t &to, const uint64_t *from) { to = from ? *from : 0; }, [](uint8_t *to, const uint8_t *from) { if (from) memcpy(to, from, 16); else memset(to, 0, 16); });
    if (small) b.x[4] = w >> 16 & 31;
    const Block old = b;
    pieces_run(&b, kindsAt + e->offset);
    // Only what changed: two of them may stand for the same register.
    each([&](uint64_t &now, uint64_t *to) { if (to && now != *reinterpret_cast<const uint64_t *>(reinterpret_cast<const char *>(&old) + (reinterpret_cast<char *>(&now) - reinterpret_cast<char *>(&b)))) *to = now; },
         [&](uint8_t *now, uint8_t *to) { if (to && memcmp(now, reinterpret_cast<const uint8_t *>(&old) + (now - reinterpret_cast<uint8_t *>(&b)), 16)) memcpy(to, now, 16); });
    if (moves) (w >> 5 & 31) == 31 ? s->sp += step : s->x[w >> 5 & 31] += step;
    s->nzcv = b.nzcv;
    return true;
}

bool toCode(const Machine &m) {
    if (*m.pc >= uint64_t(kindsAt) && *m.pc < uint64_t(kindsEnd)) {
        const auto &b = *reinterpret_cast<const Block *>(m.x[19]);
        const State &s = *b.state;
        *m.pc = b.pc;
        memcpy(m.x, s.x, sizeof s.x);
        *m.sp = s.sp;
        *m.flags = (*m.flags & ~0xf0000000u) | uint32_t(s.nzcv);
        memcpy(m.v, s.v, sizeof s.v);
        return true;
    }
    if (*m.pc < uint64_t(first) || *m.pc >= uint64_t(other)) return false;
    const uint64_t at = *m.pc - uint64_t(first);
    // The last mark at or before it, and how many of its piece's instructions lie before.
    size_t low = 0, high = markCount;
    while (high - low > 1) { const size_t i = (low + high) / 2; (marks[i] & ~3u) <= at ? low = i : high = i; }
    size_t start = low;
    while (!(marks[start] & 1)) start--;
    *m.pc = codeOf(reinterpret_cast<void *>(m.x[position])) + (low - start) * 4;
    return true;
}
void toPiece(const Machine &m) {
    if (!contains(*m.pc)) return;
    m.x[position] = uint64_t(cellOf(*m.pc));
    *m.pc = uint64_t(resume);
}
Counts counts() { return {wordsSeen, othersRun, wordsJoined}; }

}

void pieces_other(pieces::State *s, void *cell) {
    const uint64_t pc = pieces::codeOf(cell);
    if (const uint64_t n = ++pieces::othersRun; pieces::say && n >= 1024 && !(n & (n - 1))) {
        char line[60];
        snprintf(line, sizeof line, "without a piece %llu times, now %08x", static_cast<unsigned long long>(n), *reinterpret_cast<uint32_t *>(pc));
        pieces::say(line);
    }
    if (pieces::run(s, pc)) return;
    char line[60];
    snprintf(line, sizeof line, "needs a piece for %08x", *reinterpret_cast<uint32_t *>(pc));
    pieces::say ? pieces::say(line) : void(fprintf(stderr, "%s\n", line));
    abort();
}
