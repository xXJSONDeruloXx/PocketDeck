// Memory and channels, on Wine's Unix side: one Runtime for a process, one Link for each guest thread. See RUNTIME.md.
#pragma once
#include "port.h"
#include "sync.h"
#include <atomic>
#include <deque>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <vector>

namespace fexwasm {
// Pinned: native writes there must never fault, for example because the fault handler itself needs the memory. Private: of no concern to the guest.
enum class Unit : uint8_t { Normal, Pinned, Private };
constexpr uint32_t kNoThread = ~0u;
struct Hooks {
    // Guards memory and its protection. Recursive: the fault handler and ready() come back here. In Wine this is virtual_mutex.
    void (*lock)(bool take);
    // Makes native writes to a unit fault, or lets them through again. Called with the lock held.
    void (*protect)(uint32_t unit, bool watch);
    // The guest wrote to a unit without access, a guard page for example. True when it may be written now.
    bool (*ready)(uint32_t unit);
    // The guest wrote to a unit, and the native copy changes next: that copy may be mapped at other addresses as well.
    void (*changing)(uint32_t unit);
    // Asked when a unit becomes accessible.
    Unit (*kind)(uint32_t unit);
    // Starts a worker and returns its channel, 2 * kHalf bytes.
    uint8_t *(*open)(uint32_t thread);
    // The worker may be asleep.
    void (*wake)(uint32_t thread);
    // While waiting for the worker of this thread, or with kNoThread for another thread here.
    void (*pause)(uint32_t spins, uint32_t thread);
    // Another address of the unit where writes never fault, or null when it has to do without. With an old one: gives it back.
    uint8_t *(*second)(uint32_t unit, uint8_t *old);
};

struct Native {
    static constexpr uint32_t kSlots = 32768, kQuiet = 16, kMark = 0;
    enum : uint8_t { Unknown, Fresh, Known };
    uint8_t *window;
    Hooks hooks;
    uint8_t state[kGuestUnits];
    bool pins[kGuestUnits];
    uint16_t shared[kGuestUnits]; // buffers there that the GPU may write to, which no protection reports
    bool sent[kGuestUnits]; // the web's copy may hold something other than zeros
    uint8_t *seconds[kGuestUnits]; // what the web changes is written there, so that the unit stays watched
    bool single[kGuestUnits];      // it has none
    static constexpr size_t kSeconds = 4096;
    std::deque<uint32_t> recent;   // units with such an address, or that had one
    enum : uint8_t { Absent, Queued, Reused } age[kGuestUnits]; // one entry per unit in recent
    struct { uint32_t next, units; } streams[8]; // recent runs of faults: the unit after what was opened, and how many the last one opened
    uint32_t stream;
    std::vector<uint32_t> pending;
    bool beyond; // there is memory above kGuestUnits, which the web cannot have
    static constexpr uint32_t kSlab = 64;
    uint32_t idleScans = 0, lastTouched = 0;
    std::vector<std::unique_ptr<uint8_t[]>> slabs;

    void lock() { hooks.lock(true); }
    void unlock() { hooks.lock(false); }
    uint8_t *at(uint32_t unit) { return window + (uint64_t(unit) << kUnitBits); }
    uint8_t *twin(uint32_t slot);
    void watch(uint32_t unit) { hooks.protect(unit, true); }
    void unwatch(uint32_t unit) { hooks.protect(unit, false); }
    uint32_t mark() { return 0; } // protection takes effect at once
    uint32_t finished() { return 0; }
    // Called under the memory lock. Budget queries also run outside it.
    std::atomic<uint32_t> sentUnits{};
    void told(uint32_t unit) {
        if (!sent[unit]) {
            sent[unit] = true;
            sentUnits.fetch_add(1, std::memory_order_relaxed);
        }
    }
    uint8_t *into(uint32_t unit);
    void moved(uint32_t unit) { if (seconds[unit]) seconds[unit] = hooks.second(unit, seconds[unit]); single[unit] = false; }
    bool pinned(uint32_t unit) { return pins[unit] || shared[unit]; }
    uint32_t fresh(uint8_t *out, uint32_t room, bool &more);
    void pause(uint32_t spins, uint32_t *, uint32_t) { hooks.pause(spins, kNoThread); }
    void wake(uint32_t *) {}
};

class Runtime {
public:
    Runtime(uint8_t *window, const Hooks &hooks) { sync.window = window; sync.hooks = hooks; }
    ~Runtime() { for (uint32_t u = 0; u < kGuestUnits; u++) sync.moved(u); }
    // From the fault handler: true when the write may be tried again.
    bool fault(uint32_t address);
    // Compares a unit from now on, if the web has it. False when there is no room. Called with the lock held.
    bool compare(uint32_t unit) { return unit >= kGuestUnits || sync.state[unit] != Native::Known || sync.touchLocked(unit); }
    // After each change of a unit's protection, which also covers mapping, committing and guard pages.
    void access(uint32_t unit, bool readable);
    // A single protection change (including the initial address space scan).
    template<class Readable> void accessRange(uint32_t first, uint32_t end, Readable readable) {
        if (first >= end) return;
        Guard<Native> g(sync);
        for (uint32_t u = first; u < end; ++u) accessLocked(u, readable(u));
    }
    // The contents were replaced without a change of protection.
    void replaced(uint32_t address, uint64_t size);
    // The GPU may write there from now on, or no longer does.
    void shared(uint32_t address, uint64_t size, bool on);
    Sync<Native> &memory() { return sync; }
    // What the workers' modules may take. iOS ends a web page that uses about 2 GB, or less when the device has little left.
    uint64_t room();
    uint64_t most = 1600ull << 20; // with the guest's memory
    int64_t (*spare)() = nullptr; // what may still be used on the device, negative when it is short
    std::atomic<uint64_t> compiled{}; // about what WebKit made of the modules of all workers
    void hold(uint32_t unit, uint32_t cost, bool on);
    bool holds(uint32_t unit);
    std::atomic<uint32_t> shrunk{};   // how often a worker had to let go of modules

private:
    void accessLocked(uint32_t unit, bool readable);
    Sync<Native> sync{};
    std::mutex holding;
    std::unordered_map<uint32_t, uint32_t> holders; // how many threads have a unit
    std::atomic<uint64_t> left{};
    std::atomic<uint32_t> asked{};
};

// One guest thread's worker.
class Link : public Port {
public:
    Link(Runtime &r, uint32_t i) : runtime(r), index(i), channel(r.memory().hooks.open(i)) {}
    ~Link() { for (auto &[unit, cost] : units) runtime.hold(unit, cost, false); }
    Step run(uint8_t *state, uint32_t size, uint32_t rip) override;
    Step answer(const uint32_t *values, uint8_t *state, uint32_t size) override;
    bool install(uint32_t unit, const uint64_t *entries, uint32_t count, const uint8_t *wasm, uint32_t size) override;
    void forget(const uint32_t *units, uint32_t count) override;
    void quit();
    bool has(uint32_t unit) const { return units.contains(unit); }
    // The native calls that the guest made on the way, as number, size and arguments. onCalls runs them: they come before the reason that run() or
    // answer() ends with, or on their own when there are many.
    void (*onCalls)(Link &) = nullptr;
    const uint8_t *calls(uint32_t &size) { size = in().calls; return channel + kHalf + kBody + kRoom; }
    struct Where { uint32_t asked, kind, ticket, after, answered, answer, itsTicket, itsAfter; };
    Where where() { return {out().sequence, out().kind, out().ticket, out().after, in().sequence, in().kind, in().ticket, in().after}; } // for the trace of a hang
    double spent[5]{}; // of the last run, in microseconds: finding changes here, until the answer, of that guest code and finding changes there, applying them
    uint32_t work[5]{}; // Sync::Work of the web

private:
    Runtime &runtime;
    uint32_t index;
    uint8_t *channel;
    uint32_t sequence = 0;
    double answered = 0;
    std::unordered_map<uint32_t, uint32_t> units; // those that the worker keeps, in use or not, and what they take there
    uint64_t held = 0; // by all of them
    void gone(uint32_t unit);
    Message &out() { return *reinterpret_cast<Message *>(channel); }
    Message &in() { return *reinterpret_cast<Message *>(channel + kHalf); }
    void send(uint32_t kind);
    void sendEmpty(uint32_t kind);
    void receive();
    bool arrived(); // whether all of the message is there, and not only its sequence
    Step finish(uint8_t *state, uint32_t size);
};
}
