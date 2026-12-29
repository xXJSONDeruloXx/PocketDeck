// clang++ -std=c++20 -O2 -I fexwasm fexwasm/{runtime.cpp,test/pending.cpp} -o pending
#include "runtime.h"
#include <cassert>
#include <cstdio>
using namespace fexwasm;
int main() {
    Hooks hooks{};
    hooks.lock = [](bool) {};
    hooks.protect = [](uint32_t, bool) {};
    hooks.kind = [](uint32_t) { return Unit::Normal; };
    constexpr unsigned count = kRoom / (sizeof(Chunk) + kUnit);
    auto pages = std::make_unique<uint8_t[]>((count + 1) * kUnit);
    auto r = std::make_unique<Runtime>(pages.get(), hooks);
    auto &sync = r->memory();
    auto wire = std::make_unique<uint8_t[]>(kRoom);
    // An obsolete entry underneath a full set of live pages.
    r->access(count, true);
    r->access(count, false);
    for (unsigned i = 0; i < count; ++i) {
        pages[i * kUnit] = i + 1;
        r->access(i, true);
    }
    auto first = sync.collect(wire.get(), kRoom);
    assert(first.length == count * (sizeof(Chunk) + kUnit));
    for (unsigned i = 0; i < count; ++i) {
        auto p = wire.get() + i * (sizeof(Chunk) + kUnit);
        Chunk c;
        memcpy(&c, p, sizeof c);
        assert(c.unit == count - i - 1 && !c.blocks && p[sizeof c] == count - i);
    }
    // Repeated changes before the next collect. Only the final mapping is relevant.
    for (unsigned i = 0; i < 65536; ++i) {
        r->access(count, true);
        r->access(count, false);
    }
    pages[count * kUnit] = 42;
    r->access(count, true);
    auto queued = sync.pending.size();
    auto shortBatch = sync.collect(wire.get(), 0);
    assert(shortBatch.more && !shortBatch.length && sync.state[count] == Native::Fresh);
    auto next = sync.collect(wire.get(), kMaxChunk);
    assert(next.length == sizeof(Chunk) + kUnit && wire[sizeof(Chunk)] == 42);
    printf("queued=%zu more=%d,%d remaining=%zu\n", queued, first.more, next.more, sync.pending.size());
    // A scene releases several pages in ascending order. Keep a live
    // mapping below the range and another one between obsolete entries.
    r->access(0, false);
    r->access(0, true);
    const auto off = [](uint32_t) { return false; };
    const auto on = [](uint32_t) { return true; };
    for (unsigned i = 0; i < 4096; ++i) {
        r->accessRange(1, 17, on);
        r->accessRange(1, 17, off);
    }
    const auto remaining = sync.pending.size();
    r->accessRange(1, 5, on);
    r->access(2, false);
    r->access(4, false);
    pages[kUnit * 3] = 91;
    auto last = sync.collect(wire.get(), kRoom);
    assert(!last.more && last.length == 3 * (sizeof(Chunk) + kUnit));
    unsigned index = 0;
    for (unsigned unit : {3u, 1u, 0u}) {
        const auto *p = wire.get() + index++ * (sizeof(Chunk) + kUnit);
        Chunk c;
        memcpy(&c, p, sizeof c);
        assert(c.unit == unit && !c.blocks && p[sizeof c] == pages[unit * kUnit]);
    }
    printf("after ranges=%zu capacity=%zu\n", remaining, sync.pending.capacity());
    return remaining != 1 || first.more || next.more || queued != 1 || !sync.pending.empty();
}
