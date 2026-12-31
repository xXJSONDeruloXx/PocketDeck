// SPDX-License-Identifier: GPL-3.0-only
// clang++ -O2 -std=c++20 -I fexwasm fexwasm/test/lanes.cpp -o lanes
#include "sync.h"
#include <cassert>
#include <cstdio>
#include <initializer_list>
using namespace fexwasm;
struct Side {
    static constexpr uint32_t kSlots = 1;
    uint8_t page[kUnit], copy[kUnit];
    void lock() {}
    void unlock() {}
    uint8_t *into(uint32_t unit) { return unit == 1 ? page : nullptr; }
    uint8_t *twin(uint32_t) { return copy; }
};
int main() {
    static Sync<Side> s{};
    alignas(16) uint8_t wire[kMaxChunk]{};
    // The live view and its twin differ already. Never overwrite an unmarked byte of either.
    for (unsigned mirror : {0u, 1u}) {
        s.slotOf[1] = mirror;
        for (unsigned mask = 1; mask <= 65535; ++mask) {
            const Chunk c{1, 1, {}};
            const Block b{1023, uint16_t(mask)};
            memcpy(wire, &c, sizeof c);
            memcpy(wire + 16, &b, sizeof b);
            memset(wire + 32, 42, 16);
            constexpr auto at = kUnit - 16;
            memset(s.page + at, 77, 16);
            memset(s.copy + at, 99, 16);
            s.applyLocked(wire, 48);
            for (int i = 0; i < 16; ++i) {
                bool changed = mask >> i & 1;
                assert(s.page[at+i] == (changed ? 42 : 77));
                assert(s.copy[at+i] == (mirror && changed ? 42 : 99));
            }
        }
        memset(s.copy, 99, kUnit);
        memset(wire + 16, 42, kUnit);
        const Chunk c{1, 0, {}};
        memcpy(wire, &c, sizeof c);
        s.applyLocked(wire, 16 + kUnit);
        for (unsigned i = 0; i < kUnit; ++i) {
            assert(s.page[i] == 42);
            assert(s.copy[i] == (mirror ? 42 : 99));
        }
    }
    puts("All partial masks and whole pages passed with and without a twin.");
}
