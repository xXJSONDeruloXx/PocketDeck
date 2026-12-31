// Turns FEX IR into WebAssembly. Runs natively, next to FEX's own frontend.
#pragma once
#include "wasm.h"
#include "Interface/IR/IR.h"
#include "Interface/IR/IntrusiveIRList.h"
#include <functional>
#include <map>
#include <string>
#include <unordered_map>

namespace fexwasm {
// Fields behind FEX's CPUState, at this offset from the state pointer.
constexpr uint32_t kExtra = 3072;
struct Extra {
    uint32_t reason;     // why translated code returned
    uint32_t poll;       // nonzero: return at the next loop or exit
    uint32_t rounding;   // IR::RoundMode of SSE, plus FTZ in bit 2
    uint32_t trap;       // BreakDefinition: signal | trap number << 8 | si_code << 16
    uint32_t error;
    uint32_t lookup;     // address of the {pc, way} pairs
    uint32_t depth;      // guest calls that are WebAssembly calls now
    uint32_t pad;
    uint32_t scratch[16];
};
enum Reason : uint32_t { Continue = 0, Syscall = 1, Break = 2, Unsupported = 3, Stale = 4, Warm = 5, Paused = 6 }; // Stale: the code at rip changed since it was translated. Warm: it has run often without that
// A guest call is a WebAssembly call up to this depth, for a worker's stack is small. Beyond it calls are jumps, and the next return goes back to enter().
constexpr uint32_t kDepth = 100;
constexpr uint32_t kLookupBits = 16;
// A way into code is a word: the table slot of the function, and above it the block to begin with. One of a module counts slots from its first.
constexpr uint32_t kSlotBits = 20;

struct Options {
    bool is64 = false;
    uint32_t storeMap = 0; // address of one state byte per 16 KB of guest memory, 0 to leave the check out
    uint32_t warm = 0;
    std::function<const uint64_t *(unsigned)> constants;  // FEX's named vector constants
    std::function<const uint8_t *(unsigned)> indexed;
};

// Guest code that may change without notice.
struct Checks {
    std::map<uint64_t, std::vector<uint8_t>> blocks; // the bytes of each block, compared when it begins. Empty when FEX compares each instruction, or nothing does
    bool count = false; // leave with Warm after Options::warm blocks
};
struct Reloc { size_t at; enum Kind { Function, Import, Jump } kind; uint32_t id; }; // Jump: the last argument and the call of an exit to the target with this ordinal
struct Body {
    wasm::Bytes code;
    std::vector<Reloc> relocs;
};

class Module {
public:
    explicit Module(Options options) : opt(options) {}
    // Function index of the code at pc, for a direct tail call. New targets are queued.
    uint32_t target(uint64_t pc);
    // The next pc that has an index and no body yet, apart from those that elsewhere tells to have code already.
    bool next(uint64_t &pc, const std::function<bool(uint64_t)> &elsewhere = nullptr);
    void add(uint64_t pc, const FEXCore::IR::IRListView &ir, const Checks &checks = {});
    // Jumps to targets without a body go through the lookup table. First comes a word for each entry, its way, then the module.
    std::vector<uint8_t> finish();
    const std::vector<uint64_t> &entries() const { return done; }
    std::string error;

private:
    friend class Emitter;
    uint32_t type(const wasm::FuncType &t);
    uint32_t import(const std::string &name, const wasm::FuncType &t);
    wasm::FuncType blockType() const; // of the functions in the table: the registers, and the block to begin with

    Options opt;
    std::vector<wasm::FuncType> types;
    std::vector<std::pair<std::string, uint32_t>> imports;
    std::map<uint64_t, uint32_t> index; // pc -> ordinal
    std::vector<uint64_t> pcs, done; // done: the ways in
    std::map<size_t, Body> bodies; // by place in pcs
    struct Entry { uint32_t ordinal, block; };
    std::map<uint64_t, Entry> ways; // every address at which a body can be entered: its start, and where calls in it return to
    size_t cursor = 0;
    bool counts = false;
};
}
