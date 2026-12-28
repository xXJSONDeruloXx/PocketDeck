// What the CPU module needs from the side that has the memory and the workers.
#pragma once
#include <cstdint>
#include <memory>

namespace fexwasm {
struct Step {
    uint32_t kind;           // a Reason from emit.h, or kAsk
    uint32_t function, leaf; // of CPUID, or of XGETBV when leaf is ~0
};
constexpr uint32_t kAsk = 20; // Query in sync.h
constexpr uint32_t kDead = 1u << 31;
// SuspendThread for a guest thread. Its signal handler sets asked while inside is set: the thread then leaves guest code first, so that its registers are
// where other threads read them.
struct Pause { volatile uint32_t inside, asked; };
struct Port {
    // Runs guest code until it needs something. state is read and written: FEX's CPUState, padding, then Extra.
    virtual Step run(uint8_t *state, uint32_t size, uint32_t rip) = 0;
    // Goes on after kAsk.
    virtual Step answer(const uint32_t *values, uint8_t *state, uint32_t size) = 0;
    virtual bool install(uint32_t unit, const uint64_t *entries, uint32_t count, const uint8_t *wasm, uint32_t size) = 0;
    // These units, installed or not, no longer hold. Those without kDead may be installed again.
    virtual void forget(const uint32_t *units, uint32_t count) = 0;
    virtual bool paused() { return false; } // someone waits for the thread to stop
    std::shared_ptr<uint64_t> heard; // absolute cursor, owned by this worker
};
}
