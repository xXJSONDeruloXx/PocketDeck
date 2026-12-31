// Runs one guest thread's translated code. The platform supplies the channel and the native imports; see RUNTIME.md.
const THREADS = 0xf8000000, SIZE = 0x200000, STACK = 0x40000, LOOKUP = 0x40000, BOX = 0x100000;
const EXTRA = 3072, STATE = EXTRA + 96, HALF = 4 << 20, BODY = 4096, ROOM = 1 << 20;
const [Run, Install, Part, Quit, Query, Forget] = [16, 17, 18, 19, 20, 21], ONCE = 32768, LARGE = 1;

// The threads of a process share compiled modules, of which WebKit then keeps the machine code once. The page has shelf(), each worker borrower().
const UNITS = 1 << 22; // flags[unit]: the shelf has it
export const shelfFlags = () => new Uint8Array(new SharedArrayBuffer(UNITS));
export function shelf(flags) {
    const kept = new Map(); // unit -> { module, holders }
    const leave = (thread, unit, it = kept.get(unit)) => {
        if (!it) return;
        if (it.holders.size > 1) { it.holders.delete(thread); return; }
        if (!it.holders.has(thread)) return;
        Atomics.store(flags, unit, 0);
        kept.delete(unit);
    };
    return {
        message(thread, { unit, module, want, drop }, answer) {
            if (drop) for (const u of drop) leave(thread, u);
            else if (want) {
                const it = kept.get(want);
                it?.holders.add(thread);
                answer({ module: it?.module });
            } else {
                if (!kept.has(unit)) kept.set(unit, { module, holders: new Set() });
                kept.get(unit).holders.add(thread);
                Atomics.store(flags, unit, 1);
            }
        },
        // leave can remove the current entry, never insert one. Avoid copying the entire shelf at exit.
        over(thread) { kept.forEach((it, unit) => leave(thread, unit, it)); },
    };
}
export function borrower(flags, post) {
    let arrived;
    return {
        message: data => arrived(data.module),
        has: unit => unit < UNITS && Atomics.load(flags, unit) === 1,
        get: unit => new Promise(done => { arrived = done; post({ want: unit }); }), // nothing when it has just gone
        put: (unit, module) => { if (unit < UNITS) post({ unit, module }); },
        drop: units => { if (units.length) post({ drop: units }); },
    };
}

// platform: shared, a borrower(), read(view, at), write(view, at), idle(spins) between polls, for a profile sample(pc, x87 control word) when code was asked to return, and
// paused(): once true when the app wants the thread to leave guest code, collect(count): lets the engine free what is no longer used, count modules, say(text); later: calls to native libraries that wait until the next crossing (wine/web/later.mjs)
export const pollAt = thread => THREADS + thread * SIZE + EXTRA + 4 >>> 2;
export async function run(thread, memory, helpersModule, platform) {
    const base = THREADS + thread * SIZE, bytes = new Uint8Array(memory.buffer), words = new Uint32Array(memory.buffer);
    const helpers = new WebAssembly.Instance(helpersModule, { env: { memory } }).exports;
    helpers.__stack_pointer.value = base + STACK | 0;
    const lookup = base + LOOKUP, box = base + BOX, result = (base + EXTRA + 32) >>> 2;
    const table = new WebAssembly.Table({ element: "anyfunc", initial: 65536 });
    const state = new WebAssembly.Global({ value: "i32" }, base | 0);
    const query = (at, f, leaf, size) => {
        answer[6] = f; answer[7] = leaf;
        reply(Query, 0, 0, 0);
        receive();
        platform.read(inbox.subarray(BODY, BODY + size), BODY);
        bytes.set(inbox.subarray(BODY, BODY + size), at >>> 0);
    };
    const imports = {
        ...helpers, cpuid: (at, f, leaf) => query(at, f, leaf, 16), xgetbv: (at, f) => query(at, f, ~0, 8),
        cycles: () => BigInt(Math.round(performance.now() * 1e6)), random: () => crypto.getRandomValues(new BigUint64Array(1))[0],
    };
    // guest address -> way (kSlotBits in emit.h), unit -> { unit, slot, slots, entries, ways, size, used }, slot -> the same, number of slots -> free ones
    const known = new Map(), units = new Map(), owner = [], free = new Map();
    let gone = [], turn = 0, sinceTurn = 0; // units dropped by install(), and what tells which others were in use lately
    let next = 1, enter, sequence = 0, inGuest = 0, inCollect = 0;
    const place = key => lookup + ((key ^ key >>> 16) & 0xffff) * 8 >>> 2;
    // A worker under memory pressure may start a turn after only one
    // install. Remember occupied pairs until clearing the whole table wins.
    const touched = new Uint32Array(1024);
    let used = 0;
    const point = (pc, way) => {
        const key = Number(pc & 0xffffffffn), at = place(key);
        if (used < touched.length && !words[at + 1]) touched[used++] = at;
        words[at] = key; words[at + 1] = way;
    };
    // Messages pass through private memory: file handles take no shared views.
    const inbox = new Uint8Array(HALF), outbox = new Uint8Array(BODY + ROOM);
    const later = platform.later;
    const head = new Uint32Array(inbox.buffer, 0, 16), first = inbox.subarray(0, 64);
    // Link::send publishes the sequence last. Poll just that word, then
    // read the header once. A Run only needs the state following it.
    const ready = first.subarray(0, 4), registers = inbox.subarray(64, 64 + STATE);
    const output = bytes.subarray(base, base + STATE);
    const answer = new Uint32Array(outbox.buffer, 0, 16 + STATE / 4);

    // Fixed replies share outbox storage. The channel consumes each view synchronously.
    const sequenceView = outbox.subarray(0, 4), header = outbox.subarray(0, 64), full = outbox.subarray(0, 64 + STATE);

    const reply = (kind, changes, ticket, after) => {
        answer[1] = kind; answer[2] = changes; answer[3] = inCollect * 1000; answer[4] = ticket; answer[5] = after; answer[8] = inGuest * 1000;
        const calls = kind === Install ? (gone.length ? new Uint8Array(Uint32Array.from(gone).buffer) : null)
            : later && (kind < Run || kind === Part) ? later.take() : null;
        answer[9] = calls?.length ?? 0;
        for (let i = 0; i < 5; i++) answer[10 + i] = words[result + 4 + i]; // for the trace
        if (calls?.length) platform.write(calls, HALF + BODY + ROOM);
        // Link::finish only consumes state on the final guest reply.
        // A control acknowledgement without changes needs just the header.
        const headerOnly = !changes && (kind === Install || kind === Forget || kind === Part || kind === Query);
        if (!headerOnly) outbox.set(output, 64);
        if (changes) outbox.set(bytes.subarray(box, box + changes), BODY);
        const all = changes ? outbox.subarray(0, BODY + changes) : headerOnly ? header : full;
        // One write, with a checksum in the place of an order (sync.h). Other workers write to this thread's Extra, so that is taken from the copy.
        answer[0] = sequence;
        let sum = 0;
        if (changes > ONCE) sum = LARGE;
        else if (!headerOnly) {
            sum = helpers.checksum(base, EXTRA, 0);
            if (changes) sum = helpers.checksum(box, changes, sum);
            for (let i = 16 + EXTRA / 4; i < 16 + STATE / 4; i++) sum = Math.imul(sum, 31) + answer[i] | 0;
        }
        for (let i = 0; i < 15; i++) sum = Math.imul(sum, 31) + answer[i] | 0;
        answer[15] = sum;
        if (changes > ONCE) {
            answer[0] = sequence - 1;
            platform.write(all, HALF);
            answer[0] = sequence;
            platform.write(sequenceView, HALF);
        } else platform.write(all, HALF);
    };
    const receive = () => {
        for (let spins = 0; ; spins++) {
            platform.read(ready, 0);
            if (head[0] === sequence + 1 >>> 0) break;
            platform.idle(spins);
        }
        platform.read(first, 0); // the rest of the head may be older than the number
        sequence = head[0];
        const changes = head[2];
        if (changes) {
            platform.read(inbox.subarray(BODY, BODY + changes), BODY);
            bytes.set(inbox.subarray(BODY, BODY + changes), box);
        }
        helpers.apply(box, changes, head[4], head[5]);
        return head[1];
    };
    const drain = () => { reply(Part, 0, 0, 0); receive(); };
    const collect = () => { helpers.collect(box, result << 2); return [words[result], words[result + 1], words[result + 2], words[result + 3]]; };
    const use = ({ entries, ways }) => entries.forEach((pc, i) => { if (!known.has(pc)) { known.set(pc, ways[i]); point(pc, ways[i]); } });
    const unlink = ({ entries, ways }) => entries.forEach((pc, i) => {
        if (known.get(pc) !== ways[i]) return;
        known.delete(pc);
        const at = place(Number(pc & 0xffffffffn));
        if (words[at + 1] === ways[i]) words[at] = words[at + 1] = 0;
    });
    let dropped = [];
    const drop = had => {
        unlink(had);
        dropped.push(had.unit);
        const n = had.slots;
        for (let i = 0; i < n; i++) {
            table.set(had.slot + i, null);
            owner[had.slot + i] = null; // release entries and ways even if no future unit fits
        }
        units.delete(had.unit);
        if (!free.has(n)) free.set(n, []);
        free.get(n).push(had.slot);
    };
    const giveBack = () => { platform.shared.drop(dropped); dropped = []; };
    // Lets go of the share of the modules that was in use least lately.
    const shrink = share => {
        const all = [...units.values()].sort((a, b) => a.used - b.used);
        let left = all.reduce((sum, u) => sum + u.size, 0) * share;
        for (const had of all) {
            if (left <= 0) break;
            left -= had.size;
            gone.push(had.unit);
            drop(had);
        }
        giveBack();
    };
    // Without the lookup table each way in passes through run() once more, which notes the turn.
    const newTurn = () => {
        turn++; sinceTurn = 0;
        if (used === touched.length) bytes.fill(0, lookup, lookup + 0x80000);
        else for (let i = 0; i < used; i++) {
            const at = touched[i];
            words[at] = words[at + 1] = 0;
        }
        used = 0;
    };
    const install = async () => { // how it went: Installed in sync.h
        gone.length = 0;
        const size = head[3], count = head[7];
        if (!count) {
            const had = units.get(head[6]);
            if (had) { use(had); return 0; }
            return 2;
        }
        const data = inbox.subarray(BODY + ROOM, BODY + ROOM + size);
        let module, how = 0;
        if (head[8]) { how = 1; shrink(0.4); newTurn(); await platform.collect?.(gone.length); }
        if (platform.shared.has(head[6])) module = await platform.shared.get(head[6]);
        const shared = !!module;
        // The entries and ways are local to this worker even when the
        // compiled module is shared. A missed loan still needs the bytes.
        platform.read(shared ? data.subarray(0, count * 12) : data, BODY + ROOM);
        const entries = new BigUint64Array(inbox.buffer, BODY + ROOM, count).slice(), ways = new Uint32Array(inbox.buffer, BODY + ROOM + count * 8, count).slice();
        const slots = ways.reduce((most, way) => Math.max(most, (way & 0xfffff) + 1), 0);
        for (let tries = 0; !module; tries++) {
            try { module = new WebAssembly.Module(data.subarray(count * 12)); } catch (e) {
                if (tries === 20 || !platform.collect) { platform.say?.(String(e)); return 2; }
                if (!tries) { how = 1; shrink(1); }
                await platform.collect(tries ? 0 : gone.length);
            }
        }
        if (!shared) platform.shared.put(head[6], module);
        let slot = free.get(slots)?.pop();
        if (slot === undefined) {
            slot = next;
            next += slots;
            if (next > table.length) table.grow(65536);
        }
        const instance = new WebAssembly.Instance(module, {
            e: { m: memory, t: table, s: state, b: new WebAssembly.Global({ value: "i32" }, slot) }, h: imports,
        });
        enter ??= instance.exports.enter; // they are all alike
        const made = { unit: head[6], slot, slots, entries, ways: ways.map(way => way + slot), size: size + 6000, used: turn };
        units.set(head[6], made);
        for (let i = 0; i < slots; i++) owner[slot + i] = made;
        use(made);
        if ((sinceTurn += made.size) > 8 << 20) { newTurn(); await platform.collect?.(0); }
        return how;
    };
    const forget = () => {
        const size = head[7] * 4, gone = new Uint32Array(inbox.buffer, BODY + ROOM, head[7]);
        platform.read(inbox.subarray(BODY + ROOM, BODY + ROOM + size), BODY + ROOM);
        for (const id of gone) {
            const had = units.get(id & 0x7fffffff);
            if (had) id >>> 31 ? drop(had) : unlink(had);
        }
        giveBack();
    };

    bytes.fill(0, base, base + STATE);
    bytes.fill(0, lookup, lookup + 0x80000);
    for (;;) {
        const kind = receive();
        if (kind === Quit) return;
        if (kind === Install) { answer[7] = await install(); reply(Install, 0, 0, 0); continue; }
        if (kind === Forget) { forget(); reply(Forget, 0, 0, 0); continue; }
        if (kind !== Run) { reply(kind, 0, 0, 0); continue; }
        platform.read(registers, 64);
        bytes.set(registers, base);
        words[base + EXTRA + 20 >>> 2] = lookup;
        const at = head[6], guestRip = new BigUint64Array(memory.buffer, base + at, 1);
        later?.back();
        let reason = 0;
        const begun = performance.now();
        for (;;) {
            words[base + EXTRA + 4 >>> 2] = 0; // poll: other workers wait until this one has been here
            helpers.begin(thread);
            if (platform.paused?.()) { reason = 0; break; }
            const way = known.get(guestRip[0]);
            if (way === undefined) { reason = 0; break; }
            owner[way & 0xfffff].used = turn;
            point(guestRip[0], way); // another address may have had its place
            enter(way);
            reason = words[base + EXTRA >>> 2];
            if (reason) {
                if (reason !== 1 || !later || !later.put(base + at >>> 2, drain)) break;
                reason = words[base + EXTRA >>> 2] = 0;
                continue;
            }
            if (platform.sample && words[base + EXTRA + 4 >>> 2]) platform.sample(guestRip[0], bytes[base + 1200] | bytes[base + 1201] << 8);
        }
        helpers.end(thread);
        const ended = performance.now();
        inGuest = ended - begun;
        for (;;) {
            const [length, ticket, after, more] = collect();
            inCollect = performance.now() - ended;
            reply(more ? Part : reason, length, ticket, after);
            if (!more) break;
            receive();
        }
    }
}
