// node fexwasm/test/turns.mjs
import assert from "node:assert/strict";
import { run } from "../worker.mjs";

const module = new WebAssembly.Module(Uint8Array.of(0,97,115,109,1,0,0,0));
// Export a mutable stack pointer and an empty apply function.
const helpers = new WebAssembly.Module(Uint8Array.of(
    0,97,115,109,1,0,0,0, 1,4,1,96,0,0, 3,2,1,0, 6,6,1,127,1,65,0,11,
    7,27,2, 15,...Buffer.from("__stack_pointer"),3,0, 5,...Buffer.from("apply"),0,0, 10,4,1,2,0,11));
const memory = new WebAssembly.Memory({ initial: 65536, maximum: 65536, shared: true });
const lookup = new Uint32Array(memory.buffer, 0xf8040000, 2 * 65536);
const steps = [
    [1, 65536, 2], // two different PCs in the same lookup pair
    [3],
    [4, 5],
    Array.from({ length: 1100 }, (_, i) => i + 6),
    [1106],
];
let index = 0;
await run(0, memory, helpers, {
    shared: { has: () => true, get: () => module, drop() {} },
    read(view, at) {
        const words = new Uint32Array(view.buffer, view.byteOffset, view.length / 4);
        const entries = steps[index];
        if (at) {
            new BigUint64Array(view.buffer, view.byteOffset, entries.length).set(entries.map(BigInt));
            words.fill(0, entries.length * 2);
        } else if (view.length === 4) words[0] = index + 1;
        else words.set([index + 1, entries ? 17 : 19, 0, 12 * (entries?.length || 0), 0, 0, index + 1, entries?.length || 0, +(index > 1)]);
    },
    write(view, at) {
        if (at !== 4 << 20) return;
        const expected = new Map(); if (index === 1) { expected.set(1, 65536); expected.set(2, 2); }
        for (const pc of steps[index++]) expected.set((pc ^ pc >>> 16) & 65535, pc);
        for (let i = 0; i < 65536; ++i) {
            assert.equal(lookup[i * 2], expected.get(i) || 0);
            assert.equal(lookup[i * 2 + 1] !== 0, expected.has(i));
        }
    },
});
assert.equal(index, steps.length);
