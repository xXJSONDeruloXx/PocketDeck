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
#ifdef __APPLE__
#include <mach/mach.h>
#endif
#ifdef PIECES_MAC
constexpr unsigned kPosition64 = 28;
#elif defined(ARCHITECTURE_arm64ec) || defined(PIECES_EC_REGISTERS)
constexpr unsigned kPosition64 = 24;
#else
constexpr unsigned kPosition64 = 23;
#endif
#if !defined(PIECES_MAC) && (!defined(_WIN32) || !defined(ARCHITECTURE_arm64ec))
#define PIECES_32
LIBRARY(p32_)
#endif
#if !defined(_WIN32) || defined(ARCHITECTURE_arm64ec)
#define PIECES_64
LIBRARY(p64_)
#endif
extern "C" {
uint64_t pieces_arena, pieces_shift; // read by the pieces
const void *pieces_ec[2]; // the same, for enterEc
#ifdef ARCHITECTURE_arm64ec
void pieces_enter_ec();
void pieces_fill_ec();
#endif
void pieces_other(void *cell);
}

namespace pieces {
struct Cell { const void *piece; uint64_t number; };
constexpr unsigned kArenaBits = 27; // ARENA_BITS in gen.py
constexpr uint64_t kArena = 1ull << kArenaBits;
constexpr unsigned kLongest = 6;
constexpr uint64_t kPage = 4096;
constexpr uint32_t kPlain = 1u << 31; // in an offset: the piece has no use for a number
static const uint8_t *first, *kindsAt, *kindsEnd;
static void *other, *resume;
static void (*in)(uint64_t, uint64_t, void *);
static unsigned position; // the register with it
static std::atomic<uint64_t> chainsMade, wordsSeen, wordsJoined;

// From two numbers to a piece: hashed() in gen.py made it.
struct Map {
    struct Entry { uint32_t a, b, offset, id; };
    const Entry *all;
    uint32_t mask;
    static uint32_t hash(uint32_t a, uint32_t b) { const uint64_t h = (uint64_t(a) << 32 | b) * 0x9E3779B97F4A7C15ull; return uint32_t(h >> 32); }
    const uint32_t *take(const uint32_t *at, uint32_t slots) { all = reinterpret_cast<const Entry *>(at); mask = slots - 1; return at + slots * 4; }
    const Entry *find(uint32_t a, uint32_t b) const {
        for (uint32_t i = hash(a, b) & mask; all[i].id; i = (i + 1) & mask) if (all[i].a == a && all[i].b == b) return &all[i];
        return nullptr;
    }
};
static Map singles, sequences, kinds;
static const uint32_t *marks, *helpers, *combinations;
static uint32_t combinationCount;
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
    // FEX's own 4 GB hold every thread of all the programs: a game with its launcher fills them, or one with 45 threads. Above are the browser's, which Steam lends.
    MEM_ADDRESS_REQUIREMENTS in {reinterpret_cast<void *>(0x7400000000), reinterpret_cast<void *>(0x7bffffffff), align};
    MEM_EXTENDED_PARAMETER with {};
    with.Type = MemExtendedParameterAddressRequirements;
    with.Pointer = &in;
    if (void *p = ::VirtualAlloc2(nullptr, nullptr, size, MEM_RESERVE, PAGE_READWRITE, &with, 1)) return uint64_t(p);
    const uint64_t at = uint64_t(FEXCore::Allocator::VirtualAlloc(size + align, false, false)); // where no program of Windows has its own
    return at ? (at + align - 1) & ~uint64_t(align - 1) : 0;
#else
#ifdef PIECES_APP
    // The only free place of this size is from 0x7000000000 on. Games have the first 256 MB by force, and the browser needs whole blocks of 16 GB, so: in between.
    for (vm_address_t low = 0x7020000000; low < 0x7300000000; low += 1 << 28) {
        vm_address_t at = low;
        if (const auto e = vm_map(mach_task_self(), &at, size + align, 0, VM_FLAGS_FIXED, 0, 0, false, VM_PROT_NONE, VM_PROT_READ | VM_PROT_WRITE, VM_INHERIT_COPY); !e)
            return (at + align - 1) & ~uint64_t(align - 1);
    }
#endif
    void *p = mmap(nullptr, size + align, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    return p == MAP_FAILED ? 0 : (uint64_t(p) + align - 1) & ~uint64_t(align - 1);
#endif
}

// Memory for the chains below. They stay, since a thread may be in one.
static uint64_t chains, chainsUsed, chainsReady;
constexpr uint64_t kChains = 1ull << 27;
constexpr unsigned kBacks = 1 + 1 + 7 + 7 * 33 + 49 + 7 * 31 + 49 + 7 + 13 * 32 + 13 * 13 + 13 * 32 + 13 * 13; // Plan::Back

bool start(bool is64) {
    const uint32_t *t;
#define TAKE(p) first = p##first, kindsAt = p##kinds, kindsEnd = p##kindsend, t = p##table, other = reinterpret_cast<void *>(p##other), resume = reinterpret_cast<void *>(p##resume), in = p##enter
    if (is64) {
#ifdef PIECES_64
        TAKE(p64_);
#else
        return false;
#endif
    } else {
#ifdef PIECES_32
        TAKE(p32_);
#else
        return false;
#endif
    }
    position = is64 ? kPosition64 : 29;
    if (static_cast<const uint8_t *>(other) - first != t[3] || kindsEnd - kindsAt != t[5]) return false; // gen.py counted wrong
    const uint32_t *row = kinds.take(sequences.take(singles.take(t + 8, t[0]), t[1]), t[4]);
    helpers = row, combinations = helpers + t[6], marks = combinations + t[7];
    combinationCount = t[7];
    markCount = t[2];
    const uint64_t arena = reserve(kArena, kArena), cells = arena ? reserve(kArena * 4, 1 << 16) : 0;
    chains = reserve(kChains, 1 << 16);
    if (!cells || !chains) return false;
    pieces_shift = cells - arena * 4;
    pieces_arena = arena;
    if (commit(chains, 1 << 20)) { // for sample_threads in the app's Leaks.m
        const uint64_t about[] = {0x7365636569702121, arena, pieces_shift, uint64_t(first), uint64_t(other), uint64_t(kindsAt), uint64_t(kindsEnd), uint64_t(kindsAt + helpers[kBacks]), position};
        memcpy(reinterpret_cast<void *>(chains), about, sizeof about);
        chainsReady = 1 << 20;
        chainsUsed = 128;
    }
    unused[arena] = kArena;
    return true;
}
bool active() { return pieces_arena; }
const uint64_t *range() { static const uint64_t r[] = {uint64_t(first), uint64_t(kindsEnd)}; return r; }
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
void (*lost)(uint64_t, const uint64_t *);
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
    __atomic_store_n(&c->number, number, __ATOMIC_RELAXED);
    __atomic_store_n(&c->piece, piece, __ATOMIC_RELEASE);
}
constexpr uint64_t kLater = 0x6c61746572216c21; // the number of a cell that later() made
static void look(const void *at, size_t size, bool rest) { // rest: only the cells that have not been looked at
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
            if (rest && __atomic_load_n(&cellOf(pc)->number, __ATOMIC_RELAXED) != kLater) continue;
            set(cellOf(pc), best ? first + (best->offset & ~kPlain) : other, number);
        }
        wordsSeen += n;
        wordsJoined += joined;
    }
}

void changed(const void *at, size_t size) { look(at, size, false); }
void later(const void *at, size_t size) {
#ifdef __APPLE__
    // A page of code has a page of cells, and all of those are one until they are written.
    constexpr uint64_t kBlock = 1 << 20;
    static vm_address_t block;
    static std::mutex m;
    const uint64_t begin = uint64_t(cellOf(uint64_t(at) & ~(kPage - 1))), stop = uint64_t(cellOf((uint64_t(at) + size + kPage - 1) & ~(kPage - 1)));
    bool good = vm_page_size <= kPage * 4;
    {
        std::lock_guard g(m);
        if (good && !block && (good = !vm_allocate(mach_task_self(), &block, kBlock, VM_FLAGS_ANYWHERE)))
            for (uint64_t i = 0; i < kBlock; i += sizeof(Cell)) *reinterpret_cast<Cell *>(block + i) = {other, kLater};
    }
    for (uint64_t to = begin; good && to < stop; to += kBlock) {
        vm_address_t there = to;
        vm_prot_t now, most;
        good = !vm_remap(mach_task_self(), &there, std::min(kBlock, stop - to), 0, VM_FLAGS_FIXED | VM_FLAGS_OVERWRITE, mach_task_self(), block, true, &now, &most, VM_INHERIT_COPY);
    }
    if (good) return;
#endif
    changed(at, size);
}
static bool looked(const Cell *c) { // whether the cell was one of later()'s, or another thread has given it a piece since
    static std::mutex m;
    std::lock_guard g(m);
    if (__atomic_load_n(&c->piece, __ATOMIC_ACQUIRE) != other) return true;
    if (__atomic_load_n(&c->number, __ATOMIC_ACQUIRE) != kLater) return false;
    look(reinterpret_cast<void *>(codeOf(c) & ~(kPage - 1)), kPage, true);
    return true;
}

void enter(uint64_t code, uint64_t x0, uint64_t x1) { in(x0, x1, cellOf(code)); }
uint64_t cell(uint64_t code) { return uint64_t(cellOf(code)); }
#ifdef ARCHITECTURE_arm64ec
uint64_t enterEc(unsigned which, uint64_t code) {
    static uint64_t plain[2];
    plain[which] = code;
    pieces_ec[which] = active() ? static_cast<const void *>(cellOf(code)) : &plain[which];
    return reinterpret_cast<uint64_t>(which ? pieces_fill_ec : pieces_enter_ec);
}
#endif

static constexpr unsigned kField[] = {0, 5, 16, 10}, kOurs[] = {8, 12, 4, 20};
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

// A word without a piece gets a chain of them: the one instruction of its kind has registers of its own, whose contents are kept on the stack meanwhile.
enum Do : uint8_t { kConstant, kIn, kInKept, kWord, kAdd, kOut, kOutKept, kOutStack, kBack };
struct Step { Do what; uint8_t slot, from, length; uint32_t offset; uint64_t number; }; // slot: 0 to 6 of kinds.XS, then those of kinds.VS. length: instructions until it is done
constexpr unsigned kFrame = 0x510, kFirstV = 7, kNone = ~0u;
constexpr uint8_t kSlots[] = {8, 9, 12, 13, 4, 5, 20, 8, 9, 10, 11, 12, 13, 14, 15, 4, 5, 6, 7, 20};
static unsigned kept(unsigned slot) { return slot < kFirstV ? slot * 8 : 64 + (slot - kFirstV) * 16; } // from the stack pointer
static bool ours(unsigned r) { return position == 28 && (r == 28 || r == 17); } // a Mac program's own, which is in the thread's memory
static bool wide() { return position != 29; } // the stack pointer of a 64-bit program is kept, see kinds.steps()
struct Plan {
    Step steps[32];
    unsigned count = 0, used = 0;
    bool stack = false, good = true;

    // Where kinds.steps() has each
    enum { Begin, Add, Constant, In = Constant + 7, InKept = In + 7 * 33, Out = InKept + 49, OutKept = Out + 7 * 31, OutStack = OutKept + 49,
           InV = OutStack + 7, InKeptV = InV + 13 * 32, OutV = InKeptV + 13 * 13, OutKeptV = OutV + 13 * 32, Back = OutKeptV + 13 * 13 };
    static_assert(Back == kBacks);
    void add(Do what, unsigned slot, unsigned from, unsigned length, uint32_t offset, uint64_t number = 0) {
        good &= offset != kNone && count < 32;
        if (good) steps[count++] = {what, uint8_t(slot), uint8_t(from), uint8_t(length), offset, number};
    }
    int slotOf(unsigned r, bool v) const { // the one in use that is this register
        for (unsigned s = v ? kFirstV : 0; s < (v ? 20 : kFirstV); s++) if (used >> s & 1 && kSlots[s] == r) return int(s);
        return -1;
    }
    void in(unsigned slot, unsigned r, bool v) {
        const int k = slotOf(r, v);
        if (v) { const unsigned s = slot - kFirstV; k >= 0 ? add(kInKept, slot, k, 2, helpers[InKeptV + s * 13 + k - kFirstV]) : add(kIn, slot, r, 2, helpers[InV + s * 32 + r]); }
        else if (k >= 0) add(kInKept, slot, k, 2, helpers[InKept + slot * 7 + k]);
        else { if (helpers[In + slot * 33 + r] == kNone) r = 31; add(kIn, slot, r, ours(r) ? 4 : 2, helpers[In + slot * 33 + r]); } // one that the pieces use themselves: FEX saves it, but never has anything in it
        used |= 1u << slot;
    }
    void out(unsigned slot, unsigned r, bool v) {
        if (r == 32) { stack = true; add(kOutStack, slot, 0, 1, helpers[OutStack + slot]); return; }
        if (r == 31 && !v) return;
        const int k = slotOf(r, v);
        if (v) { const unsigned s = slot - kFirstV; k >= 0 ? add(kOutKept, slot, k, 1, helpers[OutKeptV + s * 13 + k - kFirstV]) : add(kOut, slot, r, 1, helpers[OutV + s * 32 + r]); }
        else if (k >= 0) add(kOutKept, slot, k, 1, helpers[OutKept + slot * 7 + k]);
        else if (helpers[Out + slot * 31 + r] != kNone) add(kOut, slot, r, ours(r) ? 3 : 1, helpers[Out + slot * 31 + r]);
    }

    Plan(uint32_t w, uint64_t pc) {
        if ((w & 0xffc00000) == 0xf9800000 || (w & 0xffe00c00) == 0xf8800000 || (w & 0xffe00c00) == 0xf8a00800) w = 0xd503201f; // a prefetch: nop
        const bool exclusive = (w & 0x3f000000) == 0x08000000, pair = (w & 0x3a000000) == 0x28000000, load = w >> 22 & 1;
        const bool store = pair ? !load : (w & 0x3a000000) == 0x38000000 && (w & 0x01200c00) != 0x00200000 && !load && (!(w >> 23 & 1) || (w >> 26 & 1));
        const bool swap = exclusive && w >> 21 & 1 && (w >> 23 & 1 || !(w >> 31)); // cas, casp
        // Those that move the base are the ones that do not, and an addition.
        uint64_t step = 0, before = 0, number;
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
        // A comparison with a small number is one with a register.
        const bool small = (w & 0x3fe00c00) == 0x3a400800;
        if (small) w &= ~0x800u;
        // and, orr, eor to the stack pointer
        const bool toStack = (w & 0x1f80001f) == 0x1200001f && (w >> 29 & 3) != 3;
        if (toStack) w &= ~31u;
        const uint32_t k = split(w, pc, number);
        if (moves) number = before;
        unsigned mask;
        const auto *e = kindOf(k, mask);
        if (!e) { good = false; return; }
        const auto each = [&](unsigned f, auto what) {
            if (!(mask >> f & 1)) return;
            const unsigned info = e->id >> (5 + 3 * f), r = f == 0 && toStack ? 31 : k >> kField[f] & 31;
            const bool v = info & 1;
            for (unsigned i = 0; i <= (info >> 1 & 3); i++)
                what(v ? kFirstV + 4 * f + i : 2 * f + i, v ? (r + i) & 31 : r + i > 31 ? 31 : r == 31 && (e->id >> (f + 1) & 1 || toStack) ? 32 : r + i, v);
        };
        const auto get = [&](unsigned slot, unsigned r, bool v) { in(slot, r, v); };
        const auto put = [&](unsigned slot, unsigned r, bool v) { out(slot, r, v); };
        each(1, get);
        if (small) { add(kConstant, 4, 0, 2, helpers[Constant + 4], w >> 16 & 31); used |= 1u << 4; }
        else each(2, get);
        each(3, get);
        each(0, get);
        add(kWord, 0, 0, e->id >> 17, e->offset, number);
        if (moves) add(kAdd, 2, 0, 2, helpers[Add], step);
        if (moves || (w & 0xbe800000) == 0x0c800000) each(1, put); // the latter: ld1 to ld4, st1 to st4
        if (load && (pair || exclusive)) each(3, put);
        if (exclusive && !(w >> 23 & 1 && !(w >> 21 & 1))) each(2, put); // what a compare and swap found, whether an exclusive store did
        if (!store && !(exclusive && (swap || !load))) each(0, put);
        for (unsigned i = 0; i < combinationCount; i++)
            if (combinations[i] == used) { add(kBack, 0, 0, unsigned(__builtin_popcount(used)) + 1 + (stack || wide()), helpers[Back + i * 2 + stack], uint64_t(cellOf(pc + 4))); return; }
        good = false;
    }
};

static bool chain(Cell *c) {
    const uint64_t pc = codeOf(c);
    const auto *at = reinterpret_cast<const uint32_t *>(pc);
    const uint32_t w = __atomic_load_n(at, __ATOMIC_SEQ_CST);
    const Plan p(w, pc);
    if (!p.good) return false;
    std::lock_guard g(memory);
    if (chainsUsed + p.count * sizeof(Cell) > chainsReady) {
        if (chainsReady == kChains || !commit(chains + chainsReady, 1 << 20)) return false;
        chainsReady += 1 << 20;
    }
    Cell *to = reinterpret_cast<Cell *>(chains + chainsUsed);
    chainsUsed += p.count * sizeof(Cell);
    for (unsigned i = 0; i < p.count; i++) set(to + i, kindsAt + p.steps[i].offset, p.steps[i].number);
    std::atomic_thread_fence(std::memory_order_seq_cst);
    const void *begin = kindsAt + helpers[Plan::Begin];
    set(c, begin, uint64_t(to));
    if (__atomic_load_n(at, __ATOMIC_SEQ_CST) != w) changed(at, 4); // another thread has just replaced it
    chainsMade++;
    return true;
}

// A thread that is in a chain: back to before its word when that has not run, else on to after it.
static bool leaveChain(const Machine &m) {
    const uint64_t ip = m.x[position];
    if (*m.pc < uint64_t(kindsAt) || *m.pc >= uint64_t(kindsEnd)) return false;
    if (ip - chains >= kChains) { *m.pc = codeOf(reinterpret_cast<void *>(ip)); return true; } // not begun, or done
    const auto *c = reinterpret_cast<const Cell *>(ip), *last = c;
    const auto *backs = kindsAt + helpers[Plan::Back];
    while (static_cast<const uint8_t *>(last->piece) < backs) last++;
    const uint64_t pc = codeOf(reinterpret_cast<void *>(last->number)) - 4;
    const uint64_t begun = *m.pc - uint64_t(kindsAt + helpers[Plan::Begin]);
    if (begun >= 4 && begun <= (wide() ? 20 : 4)) { *m.pc = pc; return true; } // the stack pointer is still its own
    const Plan p(*reinterpret_cast<const uint32_t *>(pc), pc);
    unsigned now = p.count - 1 - unsigned(last - c), word = 0, inside = 0;
    while (p.steps[word].what != kWord) word++;
    if (const uint64_t at = *m.pc - uint64_t(c->piece); at <= 4 * p.steps[now].length) inside = unsigned(at / 4); // else the jump to it is still to come
    if (inside >= p.steps[now].length && now < p.count - 1) now++, inside = 0;
    auto *frame = reinterpret_cast<uint8_t *>(*m.sp);
    auto *v = static_cast<uint8_t *>(m.v);
    const auto restore = [&](unsigned slot) { slot < kFirstV ? memcpy(&m.x[kSlots[slot]], frame + kept(slot), 8) : memcpy(v + 16 * kSlots[slot], frame + kept(slot), 16); };
    if (now <= word) {
        for (unsigned i = 0; i < now + (now < word && inside); i++) restore(p.steps[i].slot);
        if (wide()) memcpy(m.sp, frame + kFrame + 8 - (position == 28 ? 512 : 16), 8);
        else *m.sp += kFrame;
        *m.pc = pc;
        return true;
    }
    if (now == p.count - 1 && inside >= p.steps[now].length) { *m.pc = pc + 4; return true; }
    for (; now < p.count - 1; now++) {
        const Step &s = p.steps[now];
        const bool x = s.slot < kFirstV;
        const void *from = x ? static_cast<void *>(&m.x[kSlots[s.slot]]) : v + 16 * kSlots[s.slot];
        if (s.what == kAdd) m.x[kSlots[s.slot]] += s.number;
        else if (s.what == kOutStack) memcpy(frame + 56, from, 8);
        else if (s.what == kOutKept) memcpy(frame + kept(s.from), from, x ? 8 : 16);
        else memcpy(x ? static_cast<void *>(&m.x[s.from]) : v + 16 * s.from, from, x ? 8 : 16);
    }
    for (unsigned s = 0; s < 20; s++) if (p.used >> s & 1) restore(s);
    uint64_t to = *m.sp + kFrame;
    if (p.stack || wide()) memcpy(&to, frame + 56, 8);
    *m.sp = to;
    *m.pc = pc + 4;
    return true;
}

bool toCode(const Machine &m) {
    if (leaveChain(m)) return true;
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
Counts counts() { return {wordsSeen, chainsMade, wordsJoined}; }

}

void pieces_other(void *cell) {
    if (pieces::looked(static_cast<pieces::Cell *>(cell))) return;
    const uint32_t w = *reinterpret_cast<uint32_t *>(pieces::codeOf(cell));
    const bool good = pieces::chain(static_cast<pieces::Cell *>(cell));
    if (pieces::say && !pieces::dump) pieces::missing(w);
    if (good) return;
    if (pieces::lost) pieces::lost(pieces::codeOf(cell), static_cast<uint64_t *>(__builtin_frame_address(0)) + 2);
    char line[60];
    snprintf(line, sizeof line, "needs a piece for %08x", w);
    pieces::say ? pieces::say(line) : void(fprintf(stderr, "%s\n", line));
    abort();
}
