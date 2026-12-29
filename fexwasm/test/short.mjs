// node fexwasm/test/short.mjs
import assert from "node:assert/strict";
import { readFileSync } from "node:fs";
import { runInNewContext } from "node:vm";

const source = readFileSync(new URL("../wine/web/thread.mjs", import.meta.url), "utf8");
const half = 4 << 20, size = 2 * half, channel = new Uint8Array(size + 4096);
const state = Uint8Array.from({ length: 3168 }, (_, i) => i % 251);
const response = new Uint8Array(4096 + 137);
response.set(state, 64);
response.fill(53, 4096);
for (const fault of ["none", "marker", "read", "write", "throw", "sequence"]) {
    channel.fill(0);
    channel.set(state, 64);
    let mapped = false, closed = 0, removed = 0, over = 0, errors = 0;
    const file = {
        truncate() {}, flush() {}, close() { closed++; },
        read(view, { at }) {
            if (fault === "read" && at > 64) return 0;
            const n = Math.min(view.length, 7);
            view.set(channel.subarray(at, at + n));
            return n;
        },
        write(view, { at }) {
            if (fault === "marker" && at > size) return 0;
            if (fault === "write" && at === half + 4104) return 0;
            if (fault === "throw" && at === half + 16) throw Error("interrupted");
            if (fault === "sequence" && at === half && view.length === 4) return 0;
            const n = Math.min(view.length, 8);
            channel.set(view.subarray(0, n), at);
            return n;
        }
    };
    const root = {
        getFileHandle() { return { createSyncAccessHandle: () => file }; },
        removeEntry() { removed++; }
    };
    class XHR {
        open(_, path) { this.path = path; }
        send() {
            if (this.path.startsWith("/channel")) {
                mapped = true;
                this.responseText = "ok";
            } else if (this.path.startsWith("/log")) errors++;
            else this.responseText = "null";
        }
    }
    const context = {
        TextEncoder, XMLHttpRequest: XHR, navigator: { storage: { getDirectory: () => root } },
        borrower() {}, postMessage(value) { if (value === "over") over++; },
        run(thread, memory, helpers, port) {
            const input = new Uint8Array(state.length);
            port.read(input, 64);
            assert.deepEqual(input, state);
            port.write(response, half);
            port.write(Uint8Array.of(1, 0, 0, 0), half);
        }
    };
    runInNewContext(source.slice(source.indexOf("const ask")), context);
    await context.onmessage({ data: { thread: 0, p: 1 } });
    assert.equal(mapped, fault !== "marker", fault);
    assert.deepEqual([closed, removed, over, errors], [1, 1, 1, Number(fault !== "none")], fault);
    assert.equal(channel[half], Number(fault === "none"), fault);
    if (fault === "none") assert.deepEqual(channel.slice(half + 4, half + response.length), response.slice(4));
}
