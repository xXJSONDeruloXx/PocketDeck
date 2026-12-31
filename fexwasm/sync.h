// Keeps two copies of guest memory equal by exchanging the bytes that changed. See RUNTIME.md.
#pragma once
#include <cstdint>
#include <cstring>
#ifdef __wasm_simd128__
#include <wasm_simd128.h>
#endif

namespace fexwasm {
constexpr uint32_t kUnitBits = 14, kUnit = 1u << kUnitBits, kUnits = 1u << (32 - kUnitBits);
constexpr uint32_t kGuestUnits = 0xF0000000u >> kUnitBits; // the runtime's own data lies above
constexpr uint32_t kNoSlot = ~0u;

// Follows a list of chunks: a whole unit, or `blocks` entries, padding to 16 bytes, then 16 bytes for each.
struct Chunk { uint32_t unit, blocks; uint32_t pad[2]; }; // blocks 0: a whole unit
struct Block { uint16_t index, mask; };
constexpr uint32_t blockTable(uint32_t n) { return (n * sizeof(Block) + 15) & ~15u; }
constexpr uint32_t kMaxChunk = sizeof(Chunk) + blockTable(kUnit / 16) + kUnit;

template <class L> struct Guard {
    L &l;
    explicit Guard(L &x) : l(x) { l.lock(); }
    ~Guard() { l.unlock(); }
};

typedef uint8_t V16 __attribute__((vector_size(16), aligned(1), may_alias));
typedef uint64_t V2 __attribute__((vector_size(16), aligned(1), may_alias));

// Side supplies:
//   void lock(), unlock()      guards everything here
//   uint8_t *at(unit)          this side's copy
//   uint8_t *twin(slot)        room for a twin, null when there is none left
//   void watch(unit)           writes to the unit report through touch() from now on
//   void unwatch(unit)         writes go through
//   kQuiet                     crossings without a change before a unit is watched again
//   uint32_t mark()            after watch(): a time stamp, always the last one + 1 or always 0
//   uint32_t finished()        every write that began before this time stamp has ended
//   void told(unit)            the other side gets a change of the unit
//   uint8_t *into(unit)        where to apply a change to, null drops it
//   bool pinned(unit)          never watched, and so compared at every crossing
//   uint32_t fresh(out, room, more)  units the other side has never seen, as whole chunks
//   void pause(spins, batch, seen)  while waiting for another thread to change the number batch from seen; wake(batch) tells that it did
template <class Side> struct Sync : Side {
    static constexpr uint32_t kSlots = Side::kSlots;
    struct Slot { uint32_t unit; uint8_t quiet; bool closing; uint32_t since; };
    uint32_t marked = 0;
    uint32_t used = 0, freeCount = 0, next = 0;
    Slot slots[kSlots];
    uint32_t freeSlots[kSlots];
    uint32_t slotOf[kGuestUnits]; // slot + 1, 0 when the unit is watched or unknown
    static_assert(kGuestUnits <= kUnits);

    // A write to a watched unit is about to happen. False when there is no room for another twin.
    bool touch(uint32_t unit) {
        Guard<Side> g(*this);
        return touchLocked(unit);
    }
    bool touchLocked(uint32_t unit) {
        if (unit >= kGuestUnits) return true;
        if (uint32_t s = slotOf[unit]) {
            Slot &x = slots[s - 1];
            x.quiet = 0;
            if (x.closing) { x.closing = false; this->unwatch(unit); }
            return true;
        }
        if (!freeCount && used == kSlots) return false;
        uint32_t s = freeCount ? freeSlots[--freeCount] : used++;
        memcpy(this->twin(s), this->at(unit), kUnit);
        slots[s] = {unit, 0, false, 0};
        slotOf[unit] = s + 1;
        work.touched++;
        this->unwatch(unit);
        return true;
    }
    // Forgets a unit whose memory went away.
    void drop(uint32_t unit) {
        Guard<Side> g(*this);
        if (uint32_t s = slotOf[unit]) release(s - 1);
    }
    void release(uint32_t s) {
        slotOf[slots[s].unit] = 0;
        slots[s].unit = kNoSlot;
        freeSlots[freeCount++] = s;
    }
    // Batches are numbered as they are made, and applied in that order.
    struct Batch { uint32_t length, ticket, after; bool more; };
    uint32_t issued = 0, applied = 0;
    struct Work { uint32_t scans, units, changed, bytes, touched; } work{}; // for the trace: what the comparisons looked at and found
    uint32_t scans = 0, complete = 0; // scans begun, and the last one that saw everything
    // Writes changes to out. When room ran out, more is set and another call is needed.
    Batch collect(uint8_t *out, uint32_t room) {
        __atomic_thread_fence(__ATOMIC_SEQ_CST);
        const uint32_t before = __atomic_load_n(&scans, __ATOMIC_SEQ_CST);
        Guard<Side> g(*this);
        // A scan that began after this thread came here has its changes. Waiting for that batch is enough.
        if (int32_t(complete - before) > 0) return {0, 0, issued, false};
        __atomic_store_n(&scans, scans + 1, __ATOMIC_SEQ_CST);
        __atomic_thread_fence(__ATOMIC_SEQ_CST);
        bool more = false, closing = false;
        const uint32_t over = this->finished(); // before the comparisons: one of a closing unit is then the last
        const uint32_t after = issued;
        uint32_t length = this->fresh(out, room, more);
        // A high-water mark with only free slots needs no comparison
        // and must not request another batch just because room is short.
        const uint32_t limit = used == freeCount ? 0 : used;
        for (uint32_t n = 0; n < limit; n++) {
            if (length + kMaxChunk > room) { more = true; break; }
            uint32_t s = next;
            next = next + 1 >= used ? 0 : next + 1;
            Slot &x = slots[s];
            if (x.unit == kNoSlot) continue;
            const bool done = x.closing && int32_t(over - x.since) >= 0;
            uint32_t size = diff(x.unit, this->twin(s), out + length);
            length += size;
            work.units++;
            if (size) {
                work.changed++;
                this->told(x.unit);
                x.quiet = 0;
                if (x.closing) { x.closing = false; this->unwatch(x.unit); }
            } else if (done) release(s);
            else if (!x.closing && !this->pinned(x.unit) && ++x.quiet >= Side::kQuiet) { this->watch(x.unit); x.closing = closing = true; x.since = marked + Side::kMark; }
        }
        if (closing) marked = this->mark();
        if (!more) complete = scans;
        work.scans++;
        work.bytes += length;
        // Zero denotes a control message or an empty batch.
        if (length && !++issued) ++issued;
        return {length, length ? issued : 0, after, more};
    }
    uint32_t diff(uint32_t unit, uint8_t *twin, uint8_t *out) {
        const uint8_t *now = this->at(unit);
        Block table[kUnit / 16];
        uint32_t n = 0;
        uint8_t *data = out + sizeof(Chunk) + blockTable(kUnit / 16);
        for (uint32_t i = 0; i < kUnit; i += 64) {
            V2 any = {};
            for (uint32_t j = 0; j < 64; j += 16) any |= *(const V2 *)(now + i + j) ^ *(const V2 *)(twin + i + j);
            if (!(any[0] | any[1])) continue;
            for (uint32_t j = i; j < i + 64; j += 16) {
                const V16 v = *(const V16 *)(now + j), t = *(const V16 *)(twin + j);
#ifdef __wasm_simd128__
                const uint32_t mask = wasm_i8x16_bitmask(wasm_i8x16_ne((v128_t)v, (v128_t)t));
#else
                uint32_t mask = 0;
                for (int b = 0; b < 16; b++) mask |= uint32_t(v[b] != t[b]) << b;
#endif
                if (!mask) continue;
                table[n] = {uint16_t(j / 16), uint16_t(mask)};
                *(V16 *)(data + n++ * 16) = v;
                *(V16 *)(twin + j) = v;
            }
        }
        if (!n) return 0;
        const uint32_t head = sizeof(Chunk) + blockTable(n);
        const Chunk c = {unit, n, {}};
        memcpy(out, &c, sizeof c);
        memcpy(out + sizeof c, table, n * sizeof(Block));
        memmove(out + head, data, n * 16);
        return head + n * 16;
    }
    // Sends a unit as a whole. The caller has started watching it.
    uint32_t whole(uint32_t unit, const uint8_t *from, uint8_t *out) {
        const Chunk c = {unit, 0, {}};
        memcpy(out, &c, sizeof c);
        memcpy(out + sizeof c, from, kUnit);
        return sizeof c + kUnit;
    }
    void apply(const uint8_t *in, uint32_t length, uint32_t ticket, uint32_t after) {
        for (uint32_t spins = 0, seen; after && int32_t((seen = __atomic_load_n(&applied, __ATOMIC_ACQUIRE)) - after) < 0; spins++) this->pause(spins, &applied, seen);
        if (!ticket) return;
        applyLocked(in, length);
        __atomic_store_n(&applied, ticket, __ATOMIC_SEQ_CST);
        this->wake(&applied);
    }
    void applyLocked(const uint8_t *in, uint32_t length) {
        Guard<Side> g(*this);
        for (const uint8_t *end = in + length; in < end;) {
            Chunk c;
            memcpy(&c, in, sizeof c);
            in += sizeof c;
            const Block *table = (const Block *)in;
            const uint8_t *data = in + blockTable(c.blocks);
            in = data + (c.blocks ? c.blocks * 16 : kUnit);
            uint8_t *own = c.unit < kGuestUnits ? this->into(c.unit) : nullptr;
            if (!own) continue;
            const uint32_t s = slotOf[c.unit];
            uint8_t *mirror = s ? this->twin(s - 1) : nullptr;
            if (!c.blocks) {
                memcpy(own, data, kUnit);
                if (mirror) memcpy(mirror, data, kUnit);
                continue;
            }
            for (uint32_t i = 0; i < c.blocks; i++) {
                const uint32_t at = table[i].index * 16u;
                const uint8_t *src = data + i * 16;
                if (table[i].mask == 0xffff) {
                    const auto v = *(const V16 *)src;
                    *(V16 *)(own + at) = v;
                    if (mirror) *(V16 *)(mirror + at) = v;
                    continue;
                }
                // A peer may be writing the other bytes. Store exactly the marked lanes.
                for (unsigned mask = table[i].mask; mask; mask &= mask - 1) {
                    const unsigned b = __builtin_ctz(mask);
                    own[at + b] = src[b];
                    if (mirror) mirror[at + b] = src[b];
                }
            }
        }
    }
};

// The channel file: a message in each direction, then the bytes.
struct Message {
    uint32_t sequence; // written last
    uint32_t kind;     // to the web: Run, Module, Part. To the app: the reason from emit.h, or Part
    uint32_t changes;  // bytes of change records
    uint32_t extra;    // bytes of what follows them, rounded up to 16
    uint32_t ticket;   // number of this batch of changes, 0 for none
    uint32_t after;    // the batch to wait for before going on
    uint32_t table;    // Run: offset of rip in the state. Install: number of the unit
    uint32_t count;    // Install: number of entries, which come before the module's bytes; 0 for a unit that the worker still has. Forget: number of units.
                       // From the web, after Install: Installed
    uint32_t guest;    // Install: the worker has to let go of others first.
                       // From the web: microseconds in guest code, and in extra those of finding the changes
    uint32_t calls;    // from the web: bytes of the native calls that come before the reason, at kBody + kRoom. After Install: of the units that went.
    uint32_t work[5];  // from the web: Sync::Work
    uint32_t check;    // from the web: see checksum()
};
enum Installed : uint32_t { Done, Shrunk, Failed }; // Shrunk: there was no room, and the worker let go of others
enum Kind : uint32_t { Run = 16, Install, Part, Quit, Query, Forget }; // apart from the reasons in emit.h. // Query: CPUID or XGETBV of `table`, `count`, answered at kBody
constexpr uint32_t kState = 3072;               // bytes of CPU state in every message, at offset 64
constexpr uint32_t kExtraSize = 96;             // and behind them the emitter's Extra
constexpr uint32_t kBody = 4096, kHalf = 4u << 20; // the app's message starts at 0, the web's at kHalf
constexpr uint32_t kRoom = 1u << 20;               // most change records in one message; the extra bytes follow them

// A write to the file takes a worker 4.6 us on an iPhone 15 Plus, whatever its size, and no order holds within one. So a message comes in one write with a
// checksum, and has arrived when that is right. A large one comes before its sequence instead, and has a checksum of the header alone, which begins with kLarge.
// reply() in worker.mjs does the other half.
constexpr uint32_t kOnce = 32768, kLarge = 1; // most change records in one write
inline uint32_t checksum(const uint8_t *p, uint32_t size, uint32_t h) { // size: a multiple of 16
    typedef uint32_t V4 __attribute__((vector_size(16), aligned(1), may_alias));
    V4 s = {h, 1, 2, 3};
    for (uint32_t i = 0; i < size; i += 16) s = (s << 7 | s >> 25) + *(const V4 *)(p + i);
    return ((s[0] * 31 + s[1]) * 31 + s[2]) * 31 + s[3];
}
inline uint32_t checksumWords(const uint8_t *p, uint32_t count, uint32_t h) {
    for (uint32_t i = 0, w; i < count; i++) { memcpy(&w, p + i * 4, 4); h = h * 31 + w; }
    return h;
}

// The top of the shared WebAssembly memory.
constexpr uint32_t kTwins = 0xF0000000, kTwinSlots = 7168;
constexpr uint32_t kThreads = 0xF8000000, kThreadSize = 2u << 20, kMostThreads = 64;
constexpr uint32_t kThreadStack = 0x40000, kThreadLookup = 0x40000, kThreadBox = 0x100000; // offsets; the state is at 0
}
