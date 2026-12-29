// node fexwasm/test/release.mjs
import assert from "node:assert/strict";
import { readFileSync } from "node:fs";

// Expose the worker's private slot array to the test only. Check reachability
// synchronously, without depending on when the engine runs a collection.
const source = readFileSync(new URL("../worker.mjs", import.meta.url), "utf8");
const observed = source.replace("let gone = []", "platform.inspect(owner, units); let gone = []");
const { run } = await import("data:text/javascript;base64," + Buffer.from(observed).toString("base64"));
const memory = new WebAssembly.Memory({ initial: 65536, maximum: 65536, shared: true });
const module = new WebAssembly.Module(Uint8Array.of(0,97,115,109,1,0,0,0));
// Export a mutable stack pointer and an empty apply function.
const helpers = new WebAssembly.Module(Uint8Array.of(
    0,97,115,109,1,0,0,0, 1,4,1,96,0,0, 3,2,1,0, 6,6,1,127,1,65,0,11,
    7,27,2, 15,...Buffer.from("__stack_pointer"),3,0, 5,...Buffer.from("apply"),0,0, 10,4,1,2,0,11));
const install = 17, forget = 21, quit = 19;
const steps = [[install,1], [install,2], [forget,1], [forget,0x80000001], [install,3], [install,4,true], [quit]];
let owner, units, index = 0, dropped = [];
await run(0, memory, helpers, {
    inspect(o, u) { owner = o; units = u; },
    shared: { has: () => true, get: () => module, drop(list) { dropped.push(...list); } },
    read(view, at) {
        const [kind, unit, pressure] = steps[index];
        const words = new Uint32Array(view.buffer, view.byteOffset, view.length / 4);
        if (!at && view.length === 4) words[0] = index + 1;
        else if (!at) words.set([index + 1,kind,0,12,0,0,unit,1,+!!pressure]);
        else if (kind === install) words.set([unit,0,pressure ? 0 : 1]);
        else words[0] = unit;
    },
    write(view, at) {
        if (at !== 4 << 20) return;
        ++index;
        if (index === 3) assert.ok(units.has(1)); // unlink only
        if (index === 4) assert.deepEqual(dropped, [1]);
        if (index === 5) assert.equal(units.get(3).slot, 1); // reuse
        if (index === 6) assert.equal(dropped.length, 2); // pressure
        assert.equal(owner.filter(Boolean).length, [...units.values()].reduce((n, u) => n + u.slots, 0));
        for (const u of units.values()) for (let i = 0; i < u.slots; ++i)
            assert.equal(owner[u.slot + i], u);
    }
});
assert.equal(index, 6);
