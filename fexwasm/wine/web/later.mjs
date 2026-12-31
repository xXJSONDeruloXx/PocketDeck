// OpenGL's calls that need no answer wait in a queue until the thread's next crossing. See RUNTIME.md and later.py.
// tables: at, low, high (the address and the handle of OpenGL's functions), sizes, kinds, keys, each, counts (later.py), scratch: where the app puts
// the queue in the guest's addresses, for calls that point into it. shared: words that all threads of the process see.
const [Draw, Pointer, Own, Bind, Unknown, Delete, Select, Select2, Enable, Disable, Unit, Vao, Indexed, MapRange, Unmap, Flush, Remap, End] = Array.from({ length: 18 }, (_, i) => i + 1);
const ARRAY = 0x8892, ELEMENTS = 0x8893, TEXTURES = 0x8078;
const [Read, Write, Explicit, Persistent] = [1, 2, 0x10, 0x40];
const LENGTH = 1 << 20, WRITE = 0xffffffff, SLOTS = 64;

export function later(tables, shared, thread, bytes, words, say) {
    const calls = new Uint8Array(LENGTH), callWords = new Uint32Array(calls.buffer);
    let queued = 0, context = 0, state, maps = new Map(), seen = 0, wanted = null, told = false;
    // What a context is known to have. own: arrays in the program's own memory, on: those that draws read. wild: neither is known.
    const fresh = wild => ({ own: new Set(), on: new Set(), elements: 0, wild });
    const start = wild => { state = { ...fresh(wild), bound: new Map(), unit: 0, vao: 0, vaos: new Map() }; };
    start(false);
    // A context may go to another thread, which has to know that there are such arrays.
    const slot = c => 16 * ((c ^ c >>> 8) % SLOTS) + 8;
    const isWild = c => { const v = Atomics.load(shared, slot(c)); return v === -1 || v === (c | 0); };
    const setWild = c => { const v = Atomics.compareExchange(shared, slot(c), 0, c | 0); if (v && v !== (c | 0)) Atomics.store(shared, slot(c), -1); };
    const select = to => {
        if (to === context) return;
        if (context && (state.wild || state.own.size || [...state.vaos.values()].some(v => v.wild || v.own.size))) setWild(context);
        context = to;
        start(to !== 0 && isWild(to));
    };
    const buffer = target => target === ELEMENTS ? state.elements : state.bound.get(target);
    const reads = () => { // whether a draw reads the program's own memory
        if (state.wild) return true;
        for (const k of state.own) if (state.on.has(k)) return true;
        return false;
    };
    const cross = f => {
        if (!told) { told = true; say(`draws from the program's own memory, function ${f.toString(16)}, ${state.wild ? "unknown" : [...state.own].map(k => k.toString(16))}`); }
        return false;
    };
    // The addresses that buffers were mapped at stay good until a thread deletes one or maps one in another way.
    const GENERATION = 4; // word 3 is the pause flag of thread zero
    const others = () => { const g = Atomics.load(shared, GENERATION); if (g !== seen) { seen = g; maps.clear(); } };
    const changed = () => { others(); seen = Atomics.add(shared, GENERATION, 1) + 1 | 0; };
    const key = (f, a) => { const k = tables.keys[f] || words[a + 1]; return k === TEXTURES ? k + (state.unit << 16) : k; };

    // Adds a call with the values that its last argument points to. False when there is no room.
    const add = (f, size, a, extra) => {
        const whole = size + (extra + 7 & ~7);
        if (queued + whole + 8 > LENGTH) return false;
        const at = queued >>> 2;
        callWords[at] = f;
        callWords[at + 1] = whole;
        for (let i = 0; i < size >>> 2; i++) callWords[at + 2 + i] = words[a + i];
        queued += whole + 8;
        return true;
    };
    const DONE = 1, SENT = 2; // without the native side, or in the queue
    const look = (f, a, drain) => {
        const size = tables.sizes[f];
        switch (tables.kinds[f]) {
            case Draw: if (reads()) return cross(f); break;
            case Indexed: if (!state.elements || reads()) return cross(f); break;
            case Pointer:
                if (state.bound.get(ARRAY) || !words[a + size / 8 - 1]) state.own.delete(key(f, a)); // the pointer comes last
                else state.own.add(key(f, a));
                break;
            case Enable: state.on.add(key(f, a)); break;
            case Disable: state.on.delete(key(f, a)); break;
            case Unit: state.unit = words[a + 1] - 0x84c0; break;
            case Bind:
                state.bound.set(words[a + 1], words[a + tables.counts[f]]);
                if (words[a + 1] === ELEMENTS) state.elements = words[a + tables.counts[f]];
                break;
            case Vao: {
                const { own, on, elements, wild, vaos } = state;
                vaos.set(state.vao, { own, on, elements, wild });
                state.vao = words[a + 1];
                Object.assign(state, vaos.get(state.vao) ?? fresh(false));
                break;
            }
            case Own: state.wild = true; return false;
            case Unknown: state.wild ||= state.own.size > 0; state.elements = 0; state.bound.clear(); return false;
            case Delete:
                changed();
                for (let i = 0, at = words[a + 2] >>> 2; i < words[a + 1]; i++) {
                    maps.delete(words[at + i]);
                    for (const [target, name] of state.bound) if (name === words[at + i]) state.bound.set(target, 0);
                    if (state.elements === words[at + i]) state.elements = 0;
                }
                return false;
            case Select: select(words[a + 2]); return false;
            case Select2: select(words[a + 3]); return false;
            case End: changed(); maps.clear(); Atomics.compareExchange(shared, slot(words[a + 1]), words[a + 1] | 0, 0); return false;
            case Remap: changed(); maps.clear(); return false;
            case MapRange: {
                const [, target, offset, length, access] = words.subarray(a, a + 5), name = buffer(target);
                if (!name || (access & (Read | Write | Explicit | Persistent)) !== (Write | Explicit)) return false;
                others();
                const m = maps.get(name);
                // What such a map shows is undefined, and only the parts that the program names go to the buffer.
                if (m && !m.open && m.offset === offset && length <= m.length) {
                    m.open = { access };
                    words[a + 5] = m.address;
                    return DONE;
                }
                maps.delete(name);
                wanted = { name, offset, length, a };
                return false;
            }
            case Flush: {
                // The same buffer can be flushed through another binding.
                const target = words[a + 1], m = maps.get(buffer(target));
                if (!m?.open) return size ? SENT : false;
                const length = words[a + 3], from = m.address + words[a + 2];
                for (let done = 0; done < length;) {
                    const part = Math.min(length - done, LENGTH / 2);
                    if (!add(WRITE, 24, a, part)) { drain(); continue; }
                    const at = queued - (part + 7 & ~7);
                    callWords.set([target, m.offset + words[a + 2] + done, part, m.open.access], (at >>> 2) - 6);
                    calls.set(bytes.subarray(from + done, from + done + part), at);
                    done += part;
                }
                return DONE;
            }
            case Unmap: {
                const m = maps.get(buffer(words[a + 1]));
                if (!m?.open) return false;
                m.open = null;
                bytes[a * 4 + 8] = 1;
                return DONE;
            }
        }
        return size ? SENT : false;
    };
    return {
        // Puts a call off and goes on after it. The state's registers have 8 bytes each and follow rip. drain: sends the queue on its own.
        put(rip, drain) {
            if (words[rip] !== tables.at) return false;
            const esp = words[rip + 10], at = esp >>> 2;
            if (esp & 3 || words[at + 1] !== tables.low || words[at + 2] !== tables.high) return false;
            const f = words[at + 3], a = words[at + 4] >>> 2, how = look(f, a, drain);
            if (!how) return false;
            if (how === SENT) {
                const size = tables.sizes[f], extra = tables.each[f] * (tables.counts[f] ? words[a + tables.counts[f]] : 1), from = words[a + size / 8 - 1];
                if (extra > LENGTH / 2 || extra && !from || queued + size + extra + 16 > LENGTH || !add(f, size, a, extra)) return false;
                if (extra) {
                    const to = queued - (extra + 7 & ~7);
                    calls.set(bytes.subarray(from, from + extra), to);
                    callWords[(to - size >>> 2) + size / 8 - 1] = tables.scratch + to;
                }
            }
            words[rip] = words[at];
            words[rip + 2] = words[rip + 3] = 0; // STATUS_SUCCESS
            words[rip + 10] = esp + 20;
            return true;
        },
        // After a call that was not put off: where a buffer was mapped
        back() {
            if (!wanted) return;
            const { name, offset, length, a } = wanted;
            wanted = null;
            if (words[a + 5]) maps.set(name, { offset, length, address: words[a + 5], open: null });
        },
        take() { const n = queued; queued = 0; return calls.subarray(0, n); },
    };
}
