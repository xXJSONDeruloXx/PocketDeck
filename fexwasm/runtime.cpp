#include "runtime.h"
#include <algorithm>
#include <chrono>

namespace fexwasm {
uint8_t *Native::twin(uint32_t slot) {
    while (slabs.size() * kSlab <= slot) slabs.emplace_back(new uint8_t[kSlab * size_t(kUnit)]);
    return slabs[slot / kSlab].get() + (slot % kSlab) * size_t(kUnit);
}
uint8_t *Native::into(uint32_t unit) {
    if (state[unit] == Unknown && !hooks.ready(unit)) return nullptr;
    told(unit); // the guest wrote there
    if (state[unit] == Known && !pinned(unit) && !seconds[unit] && !single[unit] && hooks.second) {
        single[unit] = !(seconds[unit] = hooks.second(unit, nullptr));
        if (seconds[unit] && age[unit] != Absent) {
            // A move released the old alias, not its queue entry. Reuse
            // that entry instead of evicting the alias we just obtained.
            age[unit] = Reused;
        } else if (seconds[unit]) {
            for (; recent.size() >= kSeconds; recent.pop_front()) { // iOS counts such memory twice
                const uint32_t old = recent.front();
                if (seconds[old] && age[old] == Reused) {
                    age[old] = Queued;
                    recent.push_back(old);
                    continue;
                }
                age[old] = Absent;
                if (!seconds[old]) continue;
                seconds[old] = hooks.second(old, seconds[old]);
            }
            recent.push_back(unit);
            age[unit] = Queued;
        }
    } else if (seconds[unit]) age[unit] = Reused;
    if (seconds[unit]) return seconds[unit];
    if (!static_cast<Sync<Native> *>(this)->touchLocked(unit)) return nullptr;
    if (hooks.changing) hooks.changing(unit);
    return at(unit);
}
uint32_t Native::fresh(uint8_t *out, uint32_t room, bool &more) {
    uint32_t length = 0;
    auto &all = *static_cast<Sync<Native> *>(this);
    // Nothing holds a twin pointer across the sync lock. Only compact
    // between complete scans, and bound the work to one slab.
    const uint32_t live = all.used - all.freeCount;
    if (!live && all.used) {
        all.used = all.freeCount = all.next = 0;
        idleScans = 0;
    } else if (slabs.size() <= 1 || live > kSlab || lastTouched != all.work.touched ||
               all.complete != all.scans - 1) {
        idleScans = 0;
    } else if (++idleScans == kQuiet) {
        for (uint32_t src = live, dst = 0; src < all.used; ++src) {
            if (all.slots[src].unit == kNoSlot) continue;
            while (all.slots[dst].unit != kNoSlot) ++dst;
            memcpy(twin(dst), twin(src), kUnit);
            all.slots[dst] = all.slots[src];
            all.slotOf[all.slots[dst].unit] = dst + 1;
        }
        all.used = live;
        all.freeCount = all.next = idleScans = 0;
        slabs.resize(1);
    }
    lastTouched = all.work.touched;
    while (!pending.empty()) {
        const uint32_t unit = pending.back();
        // Only a live mapping needs room in the next batch.
        if (length + kMaxChunk > room && state[unit] == Fresh) { more = true; break; }
        pending.pop_back();
        if (state[unit] != Fresh) continue;
        if (uint32_t s = all.slotOf[unit]) all.release(s - 1);
        if (!pinned(unit)) watch(unit); // first, so that a write during the copy is noticed
        else if (!all.touchLocked(unit)) continue;
        state[unit] = Known;
        const uint8_t *from = pinned(unit) ? twin(all.slotOf[unit] - 1) : at(unit); // what later comparisons start from
        const auto *p = reinterpret_cast<const uint64_t *>(from);
        if (!sent[unit] && std::all_of(p, p + kUnit / 8, [](uint64_t v) { return !v; })) continue;
        told(unit);
        length += all.whole(unit, from, out + length);
    }
    return length;
}

bool Runtime::fault(uint32_t address) {
    const uint32_t unit = address >> kUnitBits;
    if (unit >= kGuestUnits) return false;
    Guard<Native> g(sync);
    if (sync.state[unit] != Native::Known) return false;
    // Reserve the faulting page before speculation can take the last slot.
    if (!sync.touchLocked(unit)) return false;
    // A fault takes as long as comparing 60 units. One that follows another is probably a long copy: open more each time.
    auto *s = std::find_if(std::begin(sync.streams), std::end(sync.streams), [&](auto &x) { return x.units && x.next == unit; });
    if (s == std::end(sync.streams)) {
        s = &sync.streams[sync.stream++ % std::size(sync.streams)];
        s->units = 1;
    } else s->units = std::min(s->units * 2, 64u);
    s->next = unit + s->units;
    for (uint32_t u = unit + 1; u < s->next && u < kGuestUnits; u++) if (sync.state[u] == Native::Known && !sync.slotOf[u] && !sync.touchLocked(u)) break;
    return true;
}
void Runtime::access(uint32_t unit, bool readable) {
    Guard<Native> g(sync);
    accessLocked(unit, readable);
}
void Runtime::accessLocked(uint32_t unit, bool readable) {
    if (unit >= kGuestUnits) { sync.beyond |= readable; return; }
    sync.moved(unit);
    auto &state = sync.state[unit];
    const Unit kind = readable ? sync.hooks.kind(unit) : Unit::Private;
    if (kind == Unit::Private) {
        if (uint32_t s = sync.slotOf[unit]) sync.release(s - 1);
        state = Native::Unknown;
    } else if (state == Native::Unknown) {
        state = Native::Fresh;
        sync.pins[unit] = kind == Unit::Pinned;
        sync.pending.push_back(unit);
    } else if (state == Native::Known && !sync.pinned(unit) && (!sync.slotOf[unit] || sync.slots[sync.slotOf[unit] - 1].closing)) sync.watch(unit);
}
void Runtime::shared(uint32_t address, uint64_t size, bool on) {
    if (!size) return;
    Guard<Native> g(sync);
    for (uint64_t u = address >> kUnitBits, last = (address + size - 1) >> kUnitBits; u <= last && u < kGuestUnits; u++) {
        if (!on) { if (sync.shared[u]) sync.shared[u]--; continue; } // its twin goes once it has been quiet
        sync.shared[u]++;
        if (sync.state[u] == Native::Known) sync.touchLocked(uint32_t(u));
    }
}
void Runtime::replaced(uint32_t address, uint64_t size) {
    if (!size) return;
    Guard<Native> g(sync);
    for (uint64_t u = address >> kUnitBits, last = (address + size - 1) >> kUnitBits; u <= last && u < kGuestUnits; u++) {
        sync.moved(uint32_t(u));
        if (sync.state[u] != Native::Known) continue;
        sync.state[u] = Native::Fresh;
        sync.pending.push_back(uint32_t(u));
    }
}

static double micros() { return std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now().time_since_epoch()).count(); }
void Link::send(uint32_t kind) {
    out().kind = kind;
    __atomic_store_n(&out().sequence, ++sequence, __ATOMIC_RELEASE);
    runtime.memory().hooks.wake(index);
}
void Link::sendEmpty(uint32_t kind) {
    Message &m = out();
    m.changes = m.ticket = m.after = m.extra = 0;
    send(kind);
}
bool Link::arrived() {
    const uint8_t *at = channel + kHalf;
    const Message m = in();
    if (checksumWords(at, 15, kLarge) == m.check) return true;
    uint32_t h = 0;
    if (m.changes || !(m.kind == Install || m.kind == Forget || m.kind == Part || m.kind == Query)) {
        if (m.changes > kOnce) return false;
        h = checksum(at + 64, kState, h);
        if (m.changes) h = checksum(at + kBody, m.changes, h);
        h = checksumWords(at + 64 + kState, kExtraSize / 4, h);
    }
    return checksumWords(at, 15, h) == m.check;
}
void Link::receive() {
    auto &memory = runtime.memory();
    for (uint32_t spins = 0; __atomic_load_n(&in().sequence, __ATOMIC_ACQUIRE) != sequence; spins++) memory.hooks.pause(spins, index);
    while (!arrived()) std::atomic_thread_fence(std::memory_order_acquire); // the rest of the write takes less than a microsecond
    answered = micros();
    const Message m = in();
    memory.apply(channel + kHalf + kBody, m.changes, m.ticket, m.after);
}
Step Link::finish(uint8_t *state, uint32_t size) {
    receive();
    while (in().kind == Part) { // the web has more changes or calls than fit
        if (in().calls && onCalls) onCalls(*this);
        sendEmpty(Part);
        receive();
    }
    if (in().calls && onCalls && in().kind < Run) onCalls(*this);
    if (in().kind != Query) memcpy(state, channel + kHalf + 64, size);
    return {in().kind, in().table, in().count};
}
Step Link::run(uint8_t *state, uint32_t size, uint32_t rip) {
    const double from = micros();
    for (;;) {
        const auto b = runtime.memory().collect(channel + kBody, kRoom);
        Message &m = out();
        m.changes = b.length; m.ticket = b.ticket; m.after = b.after; m.extra = 0;
        if (!b.more) break;
        send(Part);
        receive();
    }
    memcpy(channel + 64, state, size);
    out().table = rip;
    const double sent = micros();
    send(Run);
    const Step s = finish(state, size);
    spent[0] = sent - from;
    spent[1] = answered - sent;
    spent[2] = in().guest;
    spent[3] = in().extra;
    spent[4] = micros() - answered;
    memcpy(work, in().work, sizeof work);
    return s;
}
Step Link::answer(const uint32_t *values, uint8_t *state, uint32_t size) {
    memcpy(channel + kBody, values, 16);
    sendEmpty(Query);
    return finish(state, size);
}
// The machine code of a module exists once. A thread's own part is about as large as the module.
void Runtime::hold(uint32_t unit, uint32_t cost, bool on) {
    std::lock_guard g(holding);
    uint32_t &n = holders[unit];
    const uint32_t part = n == !on ? cost : cost / 8;
    if (on) { n++; compiled += part; return; }
    compiled -= part;
    if (!--n) holders.erase(unit);
}
bool Runtime::holds(uint32_t unit) { std::lock_guard g(holding); return holders.contains(unit); }
uint64_t Runtime::room() {
    if (asked++ % 64 == 0) {
        const uint64_t guest = uint64_t(sync.sentUnits.load(std::memory_order_relaxed)) << kUnitBits;
        uint64_t now = most > guest ? most - guest : 0;
        if (spare) now = std::min(now, uint64_t(std::max<int64_t>(0, int64_t(compiled.load()) + spare())));
        left = std::max(now, most / 4);
    }
    return left;
}
bool Link::install(uint32_t unit, const uint64_t *entries, uint32_t count, const uint8_t *wasm, uint32_t size) {
    if (count * 8ull + size > kHalf - kBody - kRoom) return false;
    if (units.contains(unit)) count = size = 0;
    const uint32_t cost = size * 8; // measured on an iPhone 15 Plus
    const uint64_t room = size ? runtime.room() : 0;
    const bool full = size && runtime.compiled + (runtime.holds(unit) ? cost / 8 : cost) > room && held > room / 8; // most code runs only once, when the program starts
    memcpy(channel + kBody + kRoom, entries, count * 8);
    memcpy(channel + kBody + kRoom + count * 8, wasm, size);
    Message &m = out();
    m.changes = m.ticket = m.after = 0; m.extra = count * 8 + size; m.table = unit; m.count = count; m.guest = full;
    send(Install);
    receive();
    const uint32_t how = in().count;
    if (in().calls) {
        const auto *list = reinterpret_cast<const uint32_t *>(channel + kHalf + kBody + kRoom);
        for (uint32_t i = 0; i < in().calls / 4; i++) gone(list[i]);
        runtime.shrunk++;
    }
    if (how == Failed) return false;
    if (units.emplace(unit, cost).second) held += cost, runtime.hold(unit, cost, true);
    return true;
}
void Link::gone(uint32_t unit) {
    const auto u = units.find(unit);
    if (u == units.end()) return;
    held -= u->second;
    runtime.hold(unit, u->second, false);
    units.erase(u);
}
void Link::forget(const uint32_t *list, uint32_t count) {
    constexpr uint32_t most = (kHalf - kBody - kRoom) / 4;
    for (uint32_t n; count; list += n, count -= n) {
        n = count < most ? count : most;
        memcpy(channel + kBody + kRoom, list, n * 4);
        for (uint32_t i = 0; i < n; i++) if (list[i] & kDead) gone(list[i] & ~kDead);
        Message &m = out();
        m.changes = m.ticket = m.after = 0; m.extra = n * 4; m.count = n;
        send(Forget);
        receive();
    }
}
void Link::quit() { sendEmpty(Quit); }
}
