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
    // A stale entry below a live page must not cause an empty Part.
    r->access(0, false);
    r->access(0, true);
    r->access(count, true);
    r->access(0, false);
    pages[count * kUnit] = 42;
    auto blocked = sync.collect(wire.get(), 0);
    assert(blocked.more && !blocked.length && sync.state[count] == Native::Fresh);
    auto next = sync.collect(wire.get(), kMaxChunk);
    assert(next.length == sizeof(Chunk) + kUnit && wire[sizeof(Chunk)] == 42);
    const auto left = sync.pending.size();
    auto drain = sync.collect(wire.get(), kRoom);
    assert(!drain.more && !drain.length);
    // Two live pages still require two batches. Preserve LIFO order.
    r->access(1, false);
    r->access(1, true);
    r->access(2, false);
    r->access(2, true);
    for (unsigned unit : {2u, 1u}) {
        auto batch = sync.collect(wire.get(), kMaxChunk);
        Chunk c;
        memcpy(&c, wire.get(), sizeof c);
        assert(batch.length == sizeof(Chunk) + kUnit && c.unit == unit);
        assert(batch.more == (unit == 2));
    }
    r->access(0, true);
    r->access(0, false);
    auto empty = sync.collect(wire.get(), 0);
    printf("extra batches=%d,%d,%d left=%zu\n", first.more, next.more, empty.more, left);
    return first.more || next.more || empty.more || left || empty.length || !sync.pending.empty();
}
