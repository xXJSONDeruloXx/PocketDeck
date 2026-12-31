// node fexwasm/test/borrow.mjs
import assert from "node:assert/strict";
import { run } from "../worker.mjs";

// Empty helpers as in messages.mjs.
const helpers = new WebAssembly.Module(Uint8Array.of(
    0,97,115,109,1,0,0,0, 1,4,1,96,0,0, 3,2,1,0, 6,6,1,127,1,65,0,11,
    7,51,5, 15,...Buffer.from("__stack_pointer"),3,0, 5,...Buffer.from("apply"),0,0,
    5,...Buffer.from("begin"),0,0, 3,...Buffer.from("end"),0,0, 7,...Buffer.from("collect"),0,0,
    10,4,1,2,0,11));
const memory = new WebAssembly.Memory({ initial: 65536, maximum: 65536, shared: true });
const wasm = Uint8Array.of(0,97,115,109,1,0,0,0);
const module = new WebAssembly.Module(wasm);
const data = new Uint8Array(24 + wasm.length);
new BigUint64Array(data.buffer, 0, 2).set([12n, 27n]);
new Uint32Array(data.buffer, 16, 2).set([0, 1]);
data.set(wasm, 24);

// A hit, an advertised module that disappeared, and a plain miss.
const reads = [], compiled = [];
let unit = 1;
await run(0, memory, helpers, {
    shared: {
        has: id => id !== 3,
        get: async id => id === 1 ? module : undefined,
        put(id) { compiled.push(id); },
    },
    read(view, at) {
        if (at) {
            assert.equal(at, 4096 + (1 << 20));
            reads.push(view.length);
            view.set(data.subarray(0, view.length));
        } else {
            const head = new Uint32Array(view.buffer, 0, view.length / 4);
            if (view.length === 4) head[0] = unit;
            else head.set([unit, unit === 4 ? 19 : 17, 0, data.length, 0, 0, unit, 2, 0]);
        }
    },
    write(view) {
        unit++;
        assert.equal(new Uint32Array(view.buffer)[7], 0);
    },
});
assert.equal(unit, 4);
assert.deepEqual(compiled, [2, 3]);
assert.deepEqual(reads, [24, data.length, data.length]);
