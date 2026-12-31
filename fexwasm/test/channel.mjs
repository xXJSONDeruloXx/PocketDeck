// node fexwasm/test/channel.mjs
import assert from "node:assert/strict";
import { readFileSync } from "node:fs";
import { runInNewContext } from "node:vm";

const source = readFileSync(new URL("../wine/web/thread.mjs", import.meta.url), "utf8");
for (const fail of ["", "open", "truncate", "write", "flush", "map", "later", "run", "close", "remove", "log"]) {
    let closed = 0, removed = 0, over = 0, reports = 0;
    const step = name => { if (fail === name) throw Error(name); };
    const handle = {
        truncate() { step("truncate"); }, write(view) { step("write"); return view.length; }, flush() { step("flush"); },
        close() { ++closed; step("close"); }
    };
    const root = {
        async getFileHandle() { return { createSyncAccessHandle() { step("open"); return handle; } }; },
        async removeEntry() { assert.equal(closed, 1); ++removed; step("remove"); }
    };
    class Request {
        open(_, path) { this.path = path; }
        send() {
            if (this.path.startsWith("/log")) { ++reports; step("log"); }
            else if (this.path.startsWith("/channel")) this.responseText = fail === "map" ? "no file" : "ok";
            else this.responseText = fail === "later" ? "?" : "null";
        }
    }
    const waits = [], bells = new Int32Array(new SharedArrayBuffer(3 * 64));
    const context = {
        performance,
        Atomics: {
            load: Atomics.load,
            wait(array, index, expected) {
                waits.push(expected);
                return Atomics.load(array, index) !== expected ? "not-equal" : "timed-out";
            }
        },
        XMLHttpRequest: Request, TextEncoder, navigator: { storage: { getDirectory: () => root } },
        borrower() {}, run(thread, memory, helpers, platform) {
            if (fail === "log") throw Error("worker");
            step("run");
            // A late wake must not make every subsequent wait return immediately.
            platform.idle(0);
            Atomics.add(bells, thread * 16, 1);
            platform.idle(1000);
            platform.idle(1001);
            Atomics.add(bells, thread * 16, 1);
            platform.idle(1002);
            platform.idle(1003);
        },
        postMessage(data) { assert.equal(data, "over"); ++over; }
    };
    runInNewContext(source.slice(source.indexOf("const ask")), context);
    await context.onmessage({ data: { p: 1, thread: 2, bells } });
    if (!fail) assert.deepEqual(waits, [0, 1, 1, 2]);
    const owned = fail === "open" ? 0 : 1;
    assert.deepEqual([closed, removed, over, reports], [owned, owned, 1, Number(!!fail)], fail);
}
