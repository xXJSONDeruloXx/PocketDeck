// A guest thread's worker: opens the file that the app maps, and runs worker.mjs on it.
import { borrower, run } from "./worker.mjs";
import { later } from "./later.mjs";
const ask = path => { const x = new XMLHttpRequest(); x.open("GET", path, false); x.send(); return x.responseText; };
// OPFS returns bytes transferred. A short payload must never reach reply's
// sequence publication, and a short read must not reuse a previous message.
function transfer(file, op, view, at) {
    while (view.byteLength) {
        const n = file[op](view, { at });
        if (n === view.byteLength) return;
        if (!Number.isInteger(n) || n <= 0 || n > view.byteLength) throw Error(`channel ${op} stalled`);
        at += n;
        view = view.subarray(n);
    }
}
onmessage = async ({ data: { p, thread, memory, helpers, bells, flags } }) => {
    const shared = borrower(flags, data => postMessage(data));
    onmessage = ({ data }) => shared.message(data);
    const say = s => ask(`/log?p=${p}&s=${encodeURIComponent(`thread ${thread}: ${s}`)}`);
    const name = `${p}-${thread}-${Date.now()}`, size = 8 << 20;
    const report = e => {
        try { say(e.stack ? `${e} ${e.stack}` : String(e)); }
        catch { /* the page may already be gone */ }
    };
    let root, file;
    try {
        root = await navigator.storage.getDirectory();
        file = await (await root.getFileHandle(name, { create: true })).createSyncAccessHandle();
        file.truncate(size + 4096);
        transfer(file, "write", new TextEncoder().encode(name), size);
        file.flush();
        const answer = ask(`/channel?p=${p}&n=${thread}&magic=${name}`);
        if (answer !== "ok") throw Error(answer);
        const tables = JSON.parse(ask(`/later?p=${p}&n=${thread}`));
        const bell = thread * 16;
        let since = 0, rung = 0;
        const seen = new Map();
        let count = 0;
        const sample = (pc, x87) => {
            if (!Atomics.load(bells, 1)) return;
            seen.set(pc, (seen.get(pc) ?? 0) + 1);
            if (++count < 500) return;
            say(`x87 mode ${x87.toString(16)}, hot ` + [...seen].sort((a, b) => b[1] - a[1]).slice(0, 16).map(([at, n]) => `${at.toString(16)}:${n}`).join(" "));
            seen.clear();
            count = 0;
        };
        await run(thread, memory, helpers, {
            sample, later: tables && later(tables, bells, thread, new Uint8Array(memory.buffer), new Uint32Array(memory.buffer), say),
            say, shared,
            paused: () => Atomics.load(bells, bell + 3) && Atomics.exchange(bells, bell + 3, 0),
            // Garbage that counts makes WebKit look for what is unused. It frees modules when their thread is idle, which this one never is, or when new
            // ones need the places.
            collect: async count => {
                const from = performance.now(), some = new WeakRef({});
                let tries = 0;
                // A newly created WeakRef target is kept alive for this job.
                // Give WebKit a new turn before applying pressure, and again
                // after each deref that found the target still alive.
                do {
                    await new Promise(done => setTimeout(done, 0));
                    const buffers = tries ? 8 : 2;
                    try { for (let i = 0; i < buffers; i++) new ArrayBuffer(64 << 20); } catch {} // other threads do the same
                    await new Promise(done => setTimeout(done, 5));
                } while (some.deref() && ++tries < 20);
                const between = performance.now();
                const places = [];
                while (count--) places.push(new WebAssembly.Instance(new WebAssembly.Module(new Uint8Array([0, 97, 115, 109, 1, 0, 0, 0]))));
                if (Atomics.load(bells, 1)) say(`collected in ${(between - from).toFixed(0)} ms, ${tries} tries, ${places.length} places in ${(performance.now() - between).toFixed(0)} ms`);
            },
            read: (view, at) => transfer(file, "read", view, at),
            write: (view, at) => transfer(file, "write", view, at),
            idle: spins => {
                if (!spins) { rung = Atomics.load(bells, bell); since = 0; }
                if (spins < 1000) return;
                if (!since) since = performance.now();
                const asleep = performance.now() - since;
                // The app rings when its last answer is more than 100 ms old. That takes milliseconds.
                // A late wake for the previous reply can arrive during this wait.
                // Refresh the snapshot, then check the channel again before sleeping.
                if (Atomics.wait(bells, bell, rung, asleep < 2 ? 0.05 : asleep < 10 ? 0.1 : asleep < 120 ? 0.5 : 50) === "not-equal")
                    rung = Atomics.load(bells, bell);
            },
        });
    } catch (e) {
        report(e);
    } finally {
        // Only remove a channel whose exclusive handle we acquired.
        if (file) {
            try { file.close(); } catch (e) { report(e); }
            try { await root.removeEntry(name); } catch (e) { report(e); }
        }
        postMessage("over");
    }
};
