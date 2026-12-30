// Standalone ARM64 regression. Link against the generated Pieces assembly.
#include "pieces.cpp"
#include <barrier>
#include <thread>

int main() {
    using namespace pieces;
    if (!start(true)) return 2;
    auto *word = static_cast<uint32_t *>(allocate(65536));
    if (!word) return 2;
    auto *cell = cellOf(uint64_t(word));
    constexpr uint32_t words[] = {0xcb010000, 0xf9400280};
    for (auto w : words) {
        *word = w;
        changed(word, 4);
        if (cell->piece != other || !Plan(w, uint64_t(word)).good) {
            fprintf(stderr, "Expected a fallback word, got %08x with this library\n", w);
            return 2;
        }
    }

    // Every caller saw the same miss before any of them could publish.
    constexpr unsigned rounds = 256, callers = 4;
    const auto before = counts().chains;
    std::barrier gate(callers);
    std::vector<std::thread> team;
    for (unsigned j = 0; j < callers; ++j) {
        team.emplace_back([&, j] {
            for (unsigned i = 0; i < rounds; ++i) {
                if (!j) {
                    *word = words[i % 2];
                    changed(word, 4);
                }
                gate.arrive_and_wait();
                if (std::atomic_ref(cell->piece).load(std::memory_order_acquire) != other) abort();
                gate.arrive_and_wait();
                if (!chain(cell)) abort();
                gate.arrive_and_wait();
                if (!j) {
                    const Plan expected(*word, uint64_t(word));
                    if (cell->piece != kindsAt + helpers[Plan::Begin]) abort();
                    auto *steps = reinterpret_cast<Cell *>(cell->number);
                    for (unsigned k = 0; k < expected.count; ++k) {
                        if (steps[k].piece != kindsAt + expected.steps[k].offset ||
                            steps[k].number != expected.steps[k].number) abort();
                    }
                }
            }
        });
    }
    for (auto &thread : team) thread.join();
    const auto made = counts().chains - before;
    release(word, 65536);
    printf("%llu chains for %u misses\n", static_cast<unsigned long long>(made), rounds);
    return made == rounds ? 0 : 1;
}
