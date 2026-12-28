// Build with the same flags and link inputs as test/session.cpp.
#include "code.h"
#include "emit.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>
using namespace fexwasm;
#define check(x) do { if (!(x)) { std::fprintf(stderr, "failed %d\n", __LINE__); std::abort(); } } while (0)

// Drive real translation and invalidation without executing guest code.
struct Client : Port {
    uint64_t pc = 0;
    uint32_t id = 0;
    std::vector<uint32_t> retired;
    Step run(uint8_t *state, uint32_t size, uint32_t rip) override {
        check(rip + sizeof pc <= size);
        memcpy(state + rip, &pc, sizeof pc);
        return {id ? Break : Continue, 0, 0};
    }
    Step answer(const uint32_t *, uint8_t *, uint32_t) override { std::abort(); }
    bool install(uint32_t unit, const uint64_t *, uint32_t, const uint8_t *, uint32_t) override {
        id = unit;
        return true;
    }
    void forget(const uint32_t *ids, uint32_t n) override { retired.insert(retired.end(), ids, ids + n); }
    uint32_t request(Code &code, uint64_t at) {
        pc = at;
        id = 0;
        uint8_t state[4096]{};
        check(code.execute(*this, state, sizeof state) == Break);
        return id;
    }
};
int main() {
    auto bytes = std::make_unique<uint8_t[]>(0x20000);
    Config config;
    config.multiblock = false; config.window = uintptr_t(bytes.get());
    Code code(config, [](void *, uint64_t) { return Range{0x10000, 0x10000}; }, nullptr);
    Client a, b;
    constexpr uint32_t start = 0x10000, other = start + 128;
    bytes[start] = 0x90;
    bytes[start + 1] = bytes[other] = 0xf4;
    const auto first = a.request(code, start);
    const auto second = b.request(code, other);
    check(first != second && b.request(code, start) == first);
    code.forget(start + 1, start + 2);
    check(a.request(code, other) == second);
    check(a.retired == std::vector<uint32_t>{first});
    check(b.request(code, start) == first);
    bytes[start] = 0xf4;
    code.forget(start, start + 1);
    const auto replacement = a.request(code, start);
    check(replacement != first && b.request(code, start) == replacement);
    bytes[start] = 0x90;
    code.forget(start, start + 1);
    check(b.request(code, start) == first && a.request(code, other) == second);
    check(a.retired == b.retired && a.retired.size() == 3);
    // A branch and its destination initially belong to the same unit.
    // After parking, translate the destination alone, then reactivate the branch.
    constexpr auto entry = start + 512, target = entry + 32;
    bytes[entry] = 0xeb;
    bytes[entry + 1] = 30;
    bytes[target] = 0xf4;
    const auto both = a.request(code, entry);
    check(b.request(code, target) == both);
    code.forget(entry, entry + 2);
    bytes[entry] = 0xf4;
    const auto justTarget = b.request(code, target);
    check(justTarget != both);
    bytes[entry] = 0xeb;
    check(a.request(code, entry) == both);
    check(b.request(code, target) == justTarget);
    code.forget(entry, entry + 2);
    check(b.request(code, target) == justTarget);
    check(a.request(code, entry) == both);
    code.forget(target, target + 1);
    bytes[target] = 0x90;
    bytes[target + 1] = 0xf4;
    const auto fresh = b.request(code, target);
    check(fresh != both && fresh != justTarget);
    check(a.request(code, entry) != both);
    check(a.retired == b.retired);
    // Keep one worker behind for several sweeps, then start another.
    const auto n = a.retired.size();
    {
        Client retiring;
        retiring.request(code, start);
        for (unsigned i = 0; i < 13000; ++i) {
            code.forget(start, start + 2);
            check(a.request(code, start) == first);
        }
        check(a.retired.size() == n + 13000);
        check(b.request(code, start) == first && a.retired == b.retired);
    }
    Client late;
    check(late.request(code, start) == first && late.retired.empty());
    for (unsigned i = 0; i < 5000; ++i) {
        code.forget(start, start + 2);
        check(late.request(code, start) == first);
    }
    check(late.retired == std::vector<uint32_t>(5000, first));
    check(a.request(code, start) == first && b.request(code, start) == first);
    check(a.retired == b.retired && a.retired.size() == n + 18000);
    // All readers now progress. The retired worker must no longer
    // keep the old prefix alive.
    for (unsigned i = 0; i < 20000; ++i) {
        code.forget(start, start + 2);
        check(late.request(code, start) == first);
        check(b.request(code, start) == first && a.request(code, start) == first);
    }
    check(a.retired == b.retired && late.retired == std::vector<uint32_t>(25000, first));
    puts("overlap and multiple eviction passed");
    puts("partial invalidation, unchanged neighbour, changed bytes, reuse and two ports passed");
}
