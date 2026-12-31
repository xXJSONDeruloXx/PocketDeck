// node fexwasm/test/flush.mjs
import assert from "node:assert/strict";
import { later } from "../wine/web/later.mjs";

// Entries for BindBuffer, MapBufferRange, UnmapBuffer, FlushMappedBufferRange.
const tables = { at: 42, low: 1, high: 2, kinds: [4, 14, 15, 16], sizes: [24, 0, 0, 32],
    counts: [2, 0, 0, 0], each: [0, 0, 0, 0] };
const bytes = new Uint8Array(8192), words = new Uint32Array(bytes.buffer);
const bells = new Int32Array(new SharedArrayBuffer(4096));
const queue = later(tables, bells, 0, bytes, words);
const stack = 64, args = 128, address = 4096;
function call(f, ...values) {
    words[0] = tables.at;
    words[10] = stack * 4;
    words.set([0, tables.low, tables.high, f, args * 4], stack);
    words.set([0, ...values], args);
    return queue.put(0, () => assert.fail("unexpected drain"));
}
const array = 0x8892, copy = 0x8f37;
for (const target of [array, copy]) {
    assert.ok(call(0, array, 7));
    queue.take();
    if (target === array) {
        assert.equal(call(1, array, 32, 64, 0x12, 0), false);
        words[args + 5] = address;
        queue.back();
        assert.equal(call(2, array), false);
    }
    assert.ok(call(1, array, 32, 64, 0x12, 0));
    assert.equal(words[args + 5], address);
    if (target !== array) {
        // Buffer 7 is now bound to COPY_WRITE. ARRAY refers to buffer 9.
        assert.ok(call(0, copy, 7));
        assert.ok(call(0, array, 9));
    }
    bytes.set([1, 2, 3], address + 4);
    assert.ok(call(3, target, 4, 3));
    bytes.fill(0, address, address + 64);
    assert.ok(call(2, target));
    const batch = queue.take(), at = target === array ? 0 : 64;
    assert.equal(batch.length, at + 40);
    const header = new Uint32Array(batch.buffer, at, 6);
    assert.deepEqual([...header], [0xffffffff, 32, target, 36, 3, 0x12]);
    assert.deepEqual([...batch.slice(at + 32, at + 35)], [1, 2, 3]);
}

// Another thread remaps the buffer between two maps. Consuming a pause on
// thread zero must not roll the mapping generation back to its old value.
assert.ok(call(0, array, 7));
queue.take();
tables.kinds.push(17);
tables.sizes.push(0);
const peer = later(tables, bells, 1, bytes, words);
words[0] = tables.at; words[10] = stack * 4;
words[stack + 3] = 4;
assert.equal(peer.put(0, () => assert.fail()), false);
const pause = Atomics.exchange(bells, 3, 0);
assert.equal(call(1, array, 32, 64, 0x12, 0), false);
assert.equal(pause, 0);
Atomics.store(bells, 3, 1);
words[0] = tables.at; words[10] = stack * 4;
words[stack + 3] = 4;
peer.put(0, () => assert.fail());
assert.equal(Atomics.exchange(bells, 3, 0), 1);
