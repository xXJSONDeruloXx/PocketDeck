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
extern void (*say)(const char *line); // set before start: gets the words that have no piece, and why the program ends
extern bool dump;                     // say gets FEX's code instead of the words without a piece
void *allocate(size_t size);                 // memory for code, zeroed; nullptr when there is none left
void release(void *at, size_t size);
void changed(const void *at, size_t size);   // code there is new
bool contains(uint64_t at);                  // whether it is FEX's code
void enter(uint64_t code, uint64_t x0, uint64_t x1);
// Where a fault left a thread: x0 to x30, sp, pc, the flags and the vector registers
struct Machine { uint64_t *x, *sp, *pc; uint32_t *flags; void *v; };
// True when that was in a piece: it is now at the instruction in FEX's code.
bool toCode(const Machine &m);
// Before it goes on at an address in FEX's code.
void toPiece(const Machine &m);
struct Counts { uint64_t code, other, sequences; };
Counts counts();
}
