// c++ -std=c++20 -O2 -Ifexwasm fexwasm/runtime.cpp fexwasm/test/second.cpp -o second
#include "runtime.h"
#include <cassert>
#include <cstdio>
using namespace fexwasm;

static uint8_t views[Native::kSeconds + 1];
static unsigned made, released;
int main() {
    Hooks h{};
    h.lock = [](bool) {};
    h.protect = [](uint32_t, bool) {};
    h.second = [](uint32_t u, uint8_t *old) -> uint8_t * {
        if (old) {
            assert(old == views + u);
            ++released;
            return nullptr;
        }
        ++made;
        return views + u;
    };
    auto page = std::make_unique<uint8_t[]>(kUnit);
    auto runtime = std::make_unique<Runtime>(page.get(), h);
    auto &m = runtime->memory();
    m.state[0] = Native::Known;
    // A page can move many times before another one needs a second address.
    unsigned misses = 0;
    for (unsigned i = 0; i < Native::kSeconds * 2; ++i) {
        if (m.into(0) != views) ++misses;
        runtime->access(0, false);
        m.state[0] = Native::Known;
    }
    printf("queue=%zu misses=%u copies=%u\n", m.recent.size(), misses, m.work.touched);
    const bool sparse = m.recent.size() <= 1 && !misses && !m.work.touched;
    runtime.reset();
    assert(made == released);
    if (!sparse) return 1;

    // A reused hot view gets another chance. A cold one makes room.
    runtime = std::make_unique<Runtime>(page.get(), h);
    auto &n = runtime->memory();
    for (unsigned i = 0; i <= Native::kSeconds; ++i) n.state[i] = Native::Known;
    for (unsigned i = 0; i < Native::kSeconds; ++i) assert(n.into(i) == views + i);
    assert(n.into(0) == views);
    assert(n.into(Native::kSeconds) == views + Native::kSeconds);
    assert(n.seconds[0] && !n.seconds[1]);
    assert(n.recent.size() == Native::kSeconds && made - released == Native::kSeconds);
    runtime.reset();
    assert(made == released);
    printf("allocated=%u released=%u\n", made, released);
}
