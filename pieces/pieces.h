// Runs FEX's ARM64 code without making any: see gen.py.
#pragma once
#include <cstddef>
#include <cstdint>

namespace pieces {
bool start(bool is64);                       // before FEX allocates anything
bool active();
extern void (*say)(const char *line); // set before start: gets the words that ran and have no piece of their own, and why the program ends
extern bool dump;                     // say gets FEX's code instead of the words without a piece
extern void (*lost)(uint64_t code, const uint64_t *x); // gets where a program went that has no code there, and its registers
// What FEX takes at once, from the start: it begins all over in a new one when it is full, while threads may still be in the old one, and two have room.
constexpr size_t kBuffer = 112 << 20;
void *allocate(size_t size);                 // memory for code, zeroed; nullptr when there is none left
void release(void *at, size_t size);
void changed(const void *at, size_t size);   // code there is new
void later(const void *at, size_t size);     // the same for much code of which little runs: each page is looked at when it first does
const uint64_t *range();                     // where the pieces begin and end
bool contains(uint64_t at);                  // whether it is FEX's code
void enter(uint64_t code, uint64_t x0, uint64_t x1);
uint64_t cell(uint64_t code);                // for one's own jump there: position = cell, then to the address in it
// ARM64EC: what goes into the CPU area for FEX's entry at code. 0: DispatcherLoopTopEnterEC, 1: DispatcherLoopTopEnterECFillSRA. Also when not active.
uint64_t enterEc(unsigned which, uint64_t code);
// Where a fault left a thread: x0 to x30, sp, pc, the flags and the vector registers
struct Machine { uint64_t *x, *sp, *pc; uint32_t *flags; void *v; };
// True when that was in a piece: it is now at the instruction in FEX's code.
bool toCode(const Machine &m);
// Before it goes on at an address in FEX's code.
void toPiece(const Machine &m);
struct Counts { uint64_t code, chains, sequences, stretched, lost; };
Counts counts();
}
