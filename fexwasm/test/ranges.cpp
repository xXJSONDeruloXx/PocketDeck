// clang++ -std=c++20 -O2 -I fexwasm fexwasm/{runtime.cpp,test/ranges.cpp} -o ranges
#include "runtime.h"
#include <cassert>
#include <cstdio>
using namespace fexwasm;
static unsigned locks, depth, watched;
int main() {
    Hooks h{};
    h.lock = [](bool take) {
        if (take) { ++depth; ++locks; }
        else { assert(depth); --depth; }
    };
    h.protect = [](uint32_t, bool watch) { assert(depth); watched += watch; };
    h.kind = [](uint32_t u) { assert(depth); return u == 3 ? Unit::Pinned : Unit::Normal; };
    auto pages = std::make_unique<uint8_t[]>(4 * kUnit);
    auto r = std::make_unique<Runtime>(pages.get(), h);
    auto &m = r->memory();
    auto read = [](uint32_t u) { assert(depth); return u != 1; };
    r->accessRange(2, 2, read);
    assert(!locks);
    r->accessRange(0, 4, read);
    assert(locks == 1 && !depth && m.pending == std::vector<uint32_t>({0, 2, 3}));
    alignas(16) uint8_t wire[4 * kMaxChunk];
    assert(!m.collect(wire, sizeof wire).more);
    assert(watched == 2 && m.slotOf[3] && m.pinned(3));
    r->accessRange(2, 4, read);
    assert(watched == 3);
    r->accessRange(0, 4, [](uint32_t) { return false; });
    assert(!m.slotOf[3] && !m.pending.size());
    for (unsigned i = 0; i < 4; ++i) assert(m.state[i] == Native::Unknown);
    r->accessRange(kGuestUnits - 1, kUnits, [](uint32_t u) { return u == kUnits - 1; });
    assert(!depth && m.beyond && locks == 5);
    puts("mixed protections, pinned unit, removal, upper boundary and lock count passed");
}
