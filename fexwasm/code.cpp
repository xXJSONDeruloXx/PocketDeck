#include "code.h"
#include "emit.h"
#include <FEXCore/Core/CoreState.h>
#include <cstddef>
#include <cstring>

namespace fexwasm {
constexpr uint32_t kRip = offsetof(FEXCore::Core::CPUState, rip);

constexpr size_t kParked = 48u << 20; // bytes of modules. WebKit has room for a few hundred MB of what it makes of them.

// Calls f with the guest's memory for each range of a unit and its place in the unit's bytes. False when f is, or when the code there may change.
template <class F> bool Code::each(const Unit &u, F f) {
    size_t at = 0;
    for (auto &[low, high] : u.code.ranges) {
        for (uint64_t p = low; p < high;) {
            const auto r = query(ctx, p);
            if (!r.size || r.checked || r.base > p || r.base + r.size <= p) return false;
            p = r.base + r.size;
        }
        if (!f(reinterpret_cast<const uint8_t *>(window + low), at, size_t(high - low))) return false;
        at += high - low;
    }
    return true;
}
void Code::add(const std::shared_ptr<Unit> &u) {
    active.emplace(u->id, u);
    for (uint64_t e : u->code.entries) known.emplace(e, u);
    for (auto &[low, high] : u->code.ranges) ranges.push_back({low, high, u->id});
}
void Code::unpark(const std::shared_ptr<Unit> &u) {
    for (uint64_t e : u->code.entries) {
        auto [from, to] = parked.equal_range(e);
        for (; from != to; ++from) if (from->second == u) { parked.erase(from); break; }
    }
    std::erase(oldest, u);
    parkedSize -= u->code.wasm.size();
}
void Code::park(const std::shared_ptr<Unit> &u) {
    for (uint64_t e : u->code.entries) parked.emplace(e, u);
    oldest.push_back(u);
    parkedSize += u->code.wasm.size();
    while (parkedSize > kParked) {
        const auto old = oldest.front();
        unpark(old);
        gone.push_back(old->id | kDead);
    }
}
std::shared_ptr<Code::Unit> Code::find(uint64_t pc) {
    std::lock_guard g(lock);
    if (auto it = known.find(pc); it != known.end()) return it->second;
    for (auto [from, to] = parked.equal_range(pc); from != to; ++from) {
        const auto u = from->second;
        if (!each(*u, [&](const uint8_t *now, size_t at, size_t size) { return !memcmp(now, u->bytes.data() + at, size); })) continue;
        unpark(u);
        add(u);
        return u;
    }
    auto u = std::make_shared<Unit>(Unit{++last, translator.translate(pc, [&](uint64_t to) { return known.contains(to); }, [&](uint64_t at) { return careful(at); }), {}});
    if (!u->code.error.empty() || u->code.entries.empty()) {
        error = u->code.error.empty() ? "no code" : u->code.error;
        return nullptr;
    }
    if (!each(*u, [&](const uint8_t *now, size_t, size_t size) { u->bytes.insert(u->bytes.end(), now, now + size); return true; })) u->bytes.clear();
    add(u);
    return u;
}
void Code::forget(uint64_t low, uint64_t high) {
    std::lock_guard g(lock);
    quiet.remove(low, high);
    if (high - low > 1) { // not one block that has changed
        restless.remove(low, high);
        changes.erase(changes.lower_bound(low), changes.lower_bound(high));
    }
    std::vector<uint32_t> hit;
    for (auto &r : ranges) {
        if (r.low >= high || low >= r.high) continue;
        hit.push_back(r.id);
        quiet.remove(r.low, r.high);
    }
    if (hit.empty()) return;
    std::sort(hit.begin(), hit.end());
    hit.erase(std::unique(hit.begin(), hit.end()), hit.end());
    const auto is = [&](uint32_t id) { return std::binary_search(hit.begin(), hit.end(), id); };
    std::erase_if(ranges, [&](auto &r) { return is(r.id); });
    for (uint32_t id : hit) {
        auto u = active.at(id).lock();
        active.erase(id);
        // Two translations can include the same entry. Only erase the
        // mapping owned by this unit, even when the other one is parked.
        if (u) for (uint64_t e : u->code.entries) {
            const auto it = known.find(e);
            if (it != known.end() && it->second == u) known.erase(it);
        }
        const bool keep = u && !u->bytes.empty();
        gone.push_back(keep ? id : id | kDead);
        if (keep) park(u);
    }
}
void Code::tell(Port &port) {
    std::vector<uint32_t> units;
    {
        std::lock_guard g(lock);
        const uint64_t end = first + gone.size();
        if (!port.heard) {
            port.heard = std::make_shared<uint64_t>(end);
            std::erase_if(readers, [](auto &r) { return r.expired(); });
            readers.emplace_back(port.heard);
        } else if (*port.heard < end) {
            units.assign(gone.begin() + ptrdiff_t(*port.heard - first), gone.end());
            *port.heard = end;
        }
        // Workers own their cursors. A slow worker pins the suffix it
        // has yet to read, a departed one no longer holds up reclamation.
        if (end - swept >= 4096) {
            swept = end;
            // Bound cleanup after a long pause, but catch up faster
            // than the usual 4096 new entries per sweep.
            uint64_t through = std::min(end, first + 8192);
            for (auto &r : readers) if (auto heard = r.lock()) through = std::min(through, *heard);
            while (first < through) { gone.pop_front(); ++first; }
        }
    }
    if (!units.empty()) port.forget(units.data(), uint32_t(units.size()));
}
uint32_t Code::execute(Port &port, uint8_t *state, uint32_t size) {
    for (;;) {
        if (port.paused()) return Paused;
        tell(port);
        Step s = port.run(state, size, kRip);
        while (s.kind == kAsk) {
            uint32_t values[4]{};
            if (s.leaf == ~0u) translator.xgetbv(s.function, values);
            else translator.cpuid(s.function, s.leaf, values);
            s = port.answer(values, state, size);
        }
        uint64_t pc;
        memcpy(&pc, state + kRip, sizeof pc);
        if (s.kind == Stale || s.kind == Warm) {
            std::vector<Range> ran;
            const bool warm = s.kind == Warm;
            {
                std::lock_guard g(lock);
                if (warm || ++changes[pc] >= kRestless) for (auto &r : ranges) if (r.low <= pc && pc < r.high) ran.push_back(r);
            }
            forget(pc, pc + 1);
            std::lock_guard g(lock);
            for (auto &r : ran) (warm ? quiet : restless).add(r.low, r.high);
            continue;
        }
        if (s.kind != Continue) return s.kind;
        const auto u = find(pc);
        if (!u) return Unsupported;
        const auto &c = u->code;
        if (!port.install(u->id, c.entries.data(), uint32_t(c.entries.size()), c.wasm.data(), uint32_t(c.wasm.size()))) {
            error = "the web did not take a module";
            return Unsupported;
        }
    }
}
}
