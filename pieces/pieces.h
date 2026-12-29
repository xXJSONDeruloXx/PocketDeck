// Runs FEX's ARM64 code without making any: see gen.py.
#pragma once
#include <cstddef>
#include <cstdint>

namespace pieces {
// The state that a piece without an instruction of its own works on, as gen.py saves it.
struct State {
    uint64_t x[31], sp, nzcv, pad;
    alignas(16) uint8_t v[32][16];
};
bool start(bool is64);                       // before FEX allocates anything
bool active();
void *allocate(size_t size);                 // memory for code, zeroed; nullptr when there is none left
void release(void *at, size_t size);
void changed(const void *at, size_t size);   // code there is new
bool contains(uint64_t at);                  // whether it is FEX's code
void enter(uint64_t code, uint64_t x0, uint64_t x1);
// After a fault: x are the registers x0 to x30. True when pc was in a piece: it is now the address of the instruction in FEX's code.
bool toCode(uint64_t &pc, const uint64_t *x);
// Before going on at an address in FEX's code.
void toPiece(uint64_t &pc, uint64_t *x);
struct Counts { uint64_t code, other, sequences; };
Counts counts();
}
