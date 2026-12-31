// One page for each 32-bit Windows process: its memory, and a worker for each thread. host.mm calls start, wake and pause.
import { pollAt, shelf, shelfFlags } from "./worker.mjs";
const p = new URL(location).searchParams.get("p"), log = s => fetch(`/log?p=${p}&s=${encodeURIComponent(s)}`);
addEventListener("error", e => log(`page: ${e.message}`));
addEventListener("unhandledrejection", e => log(`page: ${e.reason?.stack ?? e.reason}`));
const code = async name => WebAssembly.compile(await (await fetch(name)).arrayBuffer());
const memory = new WebAssembly.Memory({ initial: 65536, maximum: 65536, shared: true });
const web = new WebAssembly.Instance(await code("helpers.wasm"), { env: { memory } }).exports;
web.watchAll();
const helpers = await code("helpers-worker.wasm"), bells = new Int32Array(new SharedArrayBuffer(64 * 64));
const root = await navigator.storage.getDirectory();
for await (const name of root.keys()) if (name.startsWith(`${p}-`)) await root.removeEntry(name).catch(() => {});
const flags = shelfFlags(), modules = shelf(flags);
window.start = thread => {
    const w = new Worker("thread.mjs", { type: "module" });
    // The native thread slot can be reused before this worker posts "over".
    // Track module ownership by the worker lifetime, independent of the slot.
    const owner = {};
    let closed = false;
    const close = () => {
        if (closed) return;
        closed = true;
        w.terminate();
        modules.over(owner);
    };
    const send = data => {
        try { w.postMessage(data); }
        catch (e) { close(); throw e; }
    };
    w.onmessage = ({ data }) => {
        if (closed) return;
        if (data === "over") close();
        else modules.message(owner, data, send);
    };
    w.onerror = e => { close(); log(`thread ${thread}: ${e.message} ${e.filename}:${e.lineno}`); };
    w.onmessageerror = () => { close(); log(`thread ${thread}: invalid worker message`); };
    send({ p, thread, memory, helpers, bells, flags });
};
const words = new Int32Array(memory.buffer);
window.pause = thread => { Atomics.store(bells, thread * 16 + 3, 1); Atomics.store(words, pollAt(thread), 1); };
window.wake = thread => { Atomics.add(bells, thread * 16, 1); Atomics.notify(bells, thread * 16); };
const profile = await (await fetch(`/ready?p=${p}&map=${web.map() >>> 0}`)).text();
if (profile) { // with FEXWASM_TRACE=1: interrupts every thread now and then to see where it is
    Atomics.store(bells, 1, 1);
    setInterval(() => { for (let t = 0; t < 64; t++) Atomics.store(words, pollAt(t), 1); }, 5);
    // The time of one small loop, new each time: grows when WebKit has no more room for compiled code.
    let made = 0;
    setInterval(() => {
        const loop = new Uint8Array([0, 97, 115, 109, 1, 0, 0, 0, 1, 6, 1, 0x60, 1, 0x7f, 1, 0x7f, 3, 2, 1, 0, 7, 5, 1, 1, 102, 0, 0, 10, 34, 1, 32, 1, 1, 0x7f,
            3, 0x40, 0x20, 1, 0x41, 0xed, 0x9c, 1, 0x6c, 0x41, 0xb9, 0xe0, 0, 0x6a, 0x21, 1, 0x20, 0, 0x41, 1, 0x6b, 0x22, 0, 0x0d, 0, 0x0b, 0x20, 1, 0x0b, 0, 3, 1, 110, ++made & 127]);
        const { f } = new WebAssembly.Instance(new WebAssembly.Module(loop)).exports, from = performance.now();
        f(5000000);
        const now = new Uint32Array(memory.buffer, web.state() >>> 0, 68), inside = [...now.subarray(4)].flatMap((e, t) => e ? [`${t}:${e}`] : []);
        log(`a new loop takes ${(performance.now() - from).toFixed(0)} ms, lock ${now[0]}, batches ${now[1]}, applied ${now[2]}, time ${now[3]}, in guest code ${inside.join(" ")}`);
    }, 5000);
}
