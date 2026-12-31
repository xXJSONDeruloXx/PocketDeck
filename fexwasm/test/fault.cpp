// clang++ -std=c++20 -O2 -I fexwasm fexwasm/runtime.cpp fexwasm/test/fault.cpp -o fault
#include "runtime.h"
#include <cassert>
#include <cstdio>
using namespace fexwasm;

int main() {
    Hooks h{};
    h.lock = [](bool) {};
    h.protect = [](uint32_t, bool) {};
    auto pages = std::make_unique<uint8_t[]>(4 * kUnit);
    for (unsigned available : {0, 1, 2}) {
        auto r = std::make_unique<Runtime>(pages.get(), h);
        auto &m = r->memory();
        for (int i = 0; i < 4; ++i) m.state[i] = Native::Known;
        assert(r->fault(0));
        // The next fault predicts a second page. Model a full high-water
        // mark with only low slots free, without allocating 512 MiB.
        m.used = Native::kSlots;
        for (unsigned i = 1; i <= available; ++i) m.freeSlots[m.freeCount++] = i;
        const bool handled = r->fault(kUnit);
        printf("available=%u handled=%d requested=%u predicted=%u\n", available, handled, m.slotOf[1], m.slotOf[2]);
        if (handled != (available > 0) || !!m.slotOf[1] != handled || !!m.slotOf[2] != (available == 2)) return 1;
        assert(!m.freeCount && !m.slotOf[3]);
    }
}
