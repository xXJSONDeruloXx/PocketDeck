// Translated code, on the CPU module's side: finds or makes what a worker asks for.
#pragma once
#include "port.h"
#include "translate.h"
#include <algorithm>
#include <deque>
#include <memory>
#include <mutex>
#include <unordered_map>

namespace fexwasm {
class Code {
public:
    // engine: whether writable code at an address is what a program's own compiler made, and not part of a file.
    Code(const Config &config, Translator::Query query, void *ctx, bool (*engine)(void *, uint64_t) = nullptr)
        : translator(config, query, ctx), query(query), engine(engine), ctx(ctx), window(config.window) {}
    // Runs a guest thread until it needs Windows. Returns the Reason; Unsupported with error set when code cannot be translated.
    uint32_t execute(Port &port, uint8_t *state, uint32_t size);
    // Guest code in the range changed. Workers drop what was made from it when they next run.
    void forget(uint64_t low, uint64_t high);
    std::string error;

private:
    struct Unit { uint32_t id; Result code; std::vector<uint8_t> bytes; }; // the guest's, empty when they may change
    struct Range { uint64_t low, high; uint32_t id; };
    std::shared_ptr<Unit> find(uint64_t pc);
    void add(const std::shared_ptr<Unit> &u);
    void park(const std::shared_ptr<Unit> &u);
    void unpark(const std::shared_ptr<Unit> &u);
    template <class F> bool each(const Unit &u, F f);
    void tell(Port &port);
    std::mutex lock;
    Translator translator;
    Translator::Query query;
    bool (*engine)(void *, uint64_t);
    void *ctx;
    uintptr_t window;
    std::unordered_map<uint64_t, std::shared_ptr<Unit>> known;
    Ranges quiet; // code in writable memory that has run often without a change
    std::map<uint64_t, uint32_t> changes; // code of a program's compiler: how often a block there was no longer what had been translated
    Ranges restless; // where that was often
    static constexpr uint32_t kRestless = 8;
    bool careful(uint64_t pc) { return !quiet.contains(pc) && (!engine || restless.contains(pc) || !engine(ctx, pc)); }
    std::vector<Range> ranges;
    std::unordered_map<uint32_t, std::weak_ptr<Unit>> active;
    // What was unmapped or made writable, for when the same bytes are there again: programs load and unload a library many times.
    std::unordered_multimap<uint64_t, std::shared_ptr<Unit>> parked;
    std::deque<std::shared_ptr<Unit>> oldest;
    size_t parkedSize = 0;
    std::deque<uint32_t> gone; // units, in the order in which they went
    std::vector<std::weak_ptr<uint64_t>> readers;
    uint64_t first = 0, swept = 0;
    uint32_t last = 0;
};
}
