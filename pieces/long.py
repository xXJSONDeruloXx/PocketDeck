"""Whole stretches of code that is known beforehand, such as what FEX makes of .NET's runtime: up to 255 words are one signed piece, with their numbers and their
jumps to each other in it. pieces.cpp takes one only where every word is the same; the numbers that differ from phone to phone still come from the cells.

A stretch may be entered at its first word, behind a call, at a block's own beginning and where another stretch jumps to. Each of these but the first has two
instructions before the stretch, which put the position back to the first cell."""
import os
import struct

import numpy as np

LEAST, MOST = 8, 255  # words of a stretch
SEEDS = 64, 32, 24, 16, 12, 8  # how many of them its look-up reads: the most that it has. Every block of FEX's begins with the same five.
M64 = (1 << 64) - 1


def step(h, w):
    return ((h ^ h >> 29) * 0xBF58476D1CE4E5B9 + w + 1) & M64


def wide(w):  # movn, movz
    return w & 0x1f800000 == 0x12800000 and w >> 29 & 3 in (0, 2)


def movk(w):
    return w & 0x7f800000 == 0x72800000


def distance(w):
    """Of a jump, in words, and the bits that have it. None: not a jump to a fixed place."""
    if w & 0x7c000000 == 0x14000000:
        bits, at = 26, 0
    elif w & 0xff000000 == 0x54000000 or w & 0x7e000000 == 0x34000000:
        bits, at = 19, 5
    elif w & 0x7e000000 == 0x36000000:
        bits, at = 14, 5
    else:
        return None
    v = w >> at & (1 << bits) - 1
    return v - (v >> bits - 1 << bits), ((1 << bits) - 1) << at


def part(ws, i):
    """A constant made of several words, whose numbers may be others"""
    return movk(ws[i]) or wide(ws[i]) and i + 1 < len(ws) and movk(ws[i + 1]) and ws[i + 1] & 31 == ws[i] & 31


def same(ws, i, inside):
    """The word as it has to be the same, for a stretch that is ws. inside: whether jumps within it count. pieces.cpp has the same function."""
    w = ws[i]
    if part(ws, i):
        return w & 0xffe0001f
    if w & 0x1f000000 == 0x10000000:  # adr, adrp
        return w & 0x9f00001f
    if w & 0x3b000000 == 0x18000000:
        return w & 0xff00001f
    d = distance(w)
    if d and not (inside and 0 <= i + d[0] < len(ws)):
        return w & ~d[1]
    return w


def always(w):
    """A jump that is always taken, or a call"""
    return w & 0x7c000000 == 0x14000000 or w & 0xfe000000 == 0xd6000000


def begins(ws, i):
    """Where a stretch may begin. pieces.cpp looks at the same places."""
    return i == 0 or always(ws[i - 1]) or ws[i] == 0x10ffffea or (ws[i] * 0x9E3779B1 & 0xffffffff) >> 27 == 0


def calls(w):
    return w & 0xfc000000 == 0x94000000 or w & 0xfffffc1f == 0xd63f0000


def stretches(words, usable):
    """(words, the entries, where it is) for each, from the longest to the shortest at a place"""
    good = {}
    ends = np.flatnonzero(words == 0).tolist() + [len(words)]
    at = 0
    for end in ends:
        span, here, at = words[at:end].tolist(), at, end + 1
        while len(span) >= LEAST:
            n = 0  # up to a word that is no instruction, or the stub of a jump that FEX changes later
            while n < len(span):
                w = span[n]
                if w not in good:
                    good[w] = usable(w)
                if not good[w] or w == 0x14000002 and n + 1 < len(span) and span[n + 1] & 0xfffffc1f == 0xd61f0000:
                    break
                n += 1
            block, span, base, here = span[:n], span[n + 1:], here, here + n + 1
            inside = {i + distance(w)[0] for i, w in enumerate(block) if distance(w)}
            places = [i for i in range(len(block)) if begins(block, i)] + [len(block)]
            # As long as they can be, and between two places where one may begin: FEX puts a program's blocks together by how it got to them.
            for most in (MOST, 0):
                next_, i = 0, 0
                while i < len(block):
                    while places[next_] <= i:
                        next_ += 1
                    k = next_
                    while places[k] < len(block) and (places[k] - i < LEAST or places[k + 1] - i <= most):
                        k += 1
                    stop = min(places[k], i + MOST)
                    ws = tuple(block[i:stop])
                    if len(ws) >= LEAST and begins(block, i):
                        yield ws, base + i, sorted({0} | {k - i for k in inside if i < k < stop} | {k for k in range(1, len(ws)) if ws[k] == 0x10ffffea or ws[k - 1] & 0xfffffc1f == 0xd63f0000 or ws[k - 1] & 0xfc000000 == 0x94000000}
                                                   | ({len(ws)} if calls(ws[-1]) else set()))
                    i = stop


def lands(w, ip, t):
    """A call that the processor knows as one: see gen.py"""
    return w & 0xfc000000 == 0x94000000 or w & 0xfffffc1f == 0xd63f0000 and w >> 5 & 31 not in (ip, t, 30, 31)


def direct(to, t):
    """In place of a jump to what x<t> has, when that should be this way into a stretch: a jump straight there, for which the processor needs no guess. It guesses
    only some thousand of the others right, and waits for the memory with the cells each time it does not. Both registers of FEX's are free at the start of a block.
    Words with (what, stretch, way) are for table() to finish."""
    return [("page",) + to, ("low",) + to, 0xcb00016b | t << 16, 0xb500004b, ("b",) + to, 0xd61f0000 | t << 5]  # adrp x11; add x11; sub x11, x11, x<t>; cbnz x11, 2 on; b; br x<t>


def jump(w, i, ip, t):
    """Lines for word i, a call, or a jump to where a register says, when that is in FEX's code. The processor guesses where a jump goes by the place of the jump:
    one that all stretches share is guessed wrong often. The position changes last, so that a thread that is stopped before that is still at this word."""
    lines = [" adrp x%d, SYM(pieces_shift)" % t, " ldr x%d, [x%d, OFF(pieces_shift)]" % (t, t)]
    if w & 0xfc000000 == 0x94000000 or w >> 21 & 3 == 1:
        lines += [" sub x30, x%d, x%d" % (ip, t), " lsr x30, x30, #2", " add x30, x30, #%d" % (4 * i + 4)]
    lines += [" ldr x%d, [x%d, #%d]" % (ip, ip, 16 * i + 8) if w & 0xfc000000 == 0x94000000 else " add x%d, x%d, x%d, lsl #2" % (ip, t, w >> 5 & 31)]
    return lines + [" ldr x%d, [x%d]" % (t, ip), " %s x%d" % ("ret" if w & 0xfffffc1f == 0xd65f0000 else "br", t)]


def native(ws, at, ip, t, single, head, aims):
    """The code of a stretch at this offset: a list of words, and how many each word has, and where a call returns to, by the word
    there. None: something in it has no piece. aims: by the word, the stretch where its jump should go, and which way in."""
    out, counts, jumps, later, back = [], [], [], [], {}
    ldr = lambda d, i: 0xf9400000 | (16 * i + 8) // 8 << 10 | ip << 5 | d
    go = [0xf9400000 | ip << 5 | t, 0xd61f0000 | t << 5]
    to = lambda i: [0x91000000 | 16 * i << 10 | ip << 5 | ip]
    for i, w in enumerate(ws):
        before = len(out)
        d = distance(w)
        if d and w & 0xfc000000 != 0x94000000:
            if 0 <= i + d[0] < len(ws):
                jumps.append((len(out), w & ~d[1], i + d[0], d[1]))
                out.append(0)
            elif w & 0x7c000000 == 0x14000000:
                out += [ldr(ip, i)] + (go[:1] + direct(aims[i], t) if i in aims else go)
            else:
                jumps.append((len(out), w & ~d[1], ~len(later), d[1]))
                later.append([ldr(ip, i)] + (go[:1] + direct(aims[i], t) if i in aims else go))
                out.append(0)
        elif w & 0xfc000000 == 0x94000000 or w & 0xfe000000 == 0xd6000000:
            k = w & 0xfc000000 if d else w
            if k not in single:
                return None
            away, r = (to(i) if i else []) + [(single[k],)], w >> 5 & 31
            if not d and r in (ip, t, 30, 31):
                out += away
            elif not d:
                out += [" adrp x%d, SYM(pieces_arena)" % t, " ldr x%d, [x%d, OFF(pieces_arena)]" % (t, t), " sub x%d, x%d, x%d" % (t, r, t), " lsr x%d, x%d, #ARENA_BITS" % (t, t)]
                jumps.append((len(out), 0xb5000000 | t, ~len(later), 0xffffe0))  # cbnz: to native code
                later.append(away)
                out.append(0)
            if lands(w, ip, t):
                out.append(0x94000000 | (3 if i + 1 < len(ws) else 1 + 8 * bool(head)))  # bl, over what comes back: that goes on here with the next word
                if i + 1 == len(ws) and head:  # landing() in gen.py
                    back[i + 1] = len(out)
                    out += [0xf9400400 | ip << 5 | 10, head[0], head[1], 0x3400006b, 0xf8440c00 | ip << 5 | t, go[1], 0xf8450c00 | ip << 5 | t, go[1]]
                if i + 1 < len(ws):
                    back[i + 1] = len(out)
                    out.append(0xd1000000 | 16 * (i + 1) << 10 | ip << 5 | ip)
                    jumps.append((len(out), 0x14000000, i + 1, 0x3ffffff))
                    out.append(0)
            if d or r not in (ip, t, 30, 31):
                out += jump(w, i, ip, t)
                if i in aims:
                    out[-1:] = direct(aims[i], t)
        elif w & 0x1f000000 == 0x10000000 or wide(w) and part(ws, i):
            out.append(ldr(w & 31, i))
        elif movk(w):
            lsb = (w >> 21 & 3) * 16
            out += [ldr(t, i), (0xb3400000 | (64 - lsb & 63) << 16 if w >> 31 else 0x33000000 | (32 - lsb & 31) << 16) | 15 << 10 | t << 5 | w & 31]
        elif w & 0x3b000000 == 0x18000000:
            size, v = w >> 30, w >> 26 & 1
            if size == 3:
                return None
            out += [ldr(t, i), ((0xbd400000, 0xfd400000, 0x3dc00000) if v else (0xb9400000, 0xf9400000, 0xb9800000))[size] | t << 5 | w & 31]
        elif w != 0xd503201f:
            out.append(w)
        counts.append(len(out) - before)
    if not always(ws[-1]) or ws[-1] & 0xfc000000 == 0x94000000 or ws[-1] & 0xfffffc1f == 0xd63f0000:
        out += to(len(ws)) + go
    starts = np.cumsum([0] + counts).tolist()
    for n, code in enumerate(later):
        later[n] = len(out)
        out += code
    for where, w, target, field in jumps:
        delta = (starts[target] if target >= 0 else later[~target]) - where
        out[where] = w | (delta << (0 if field & 1 else 5)) & field
    for n, w in enumerate(out):
        if type(w) is tuple and len(w) == 1:  # to a piece that all share
            out[n] = 0x14000000 | (w[0] - at - 4 * n) // 4 & 0x3ffffff
    return out, counts, back


# Recordings have to come from a FEX that puts out the same words as the phone's: what depends on _WIN32 or ARCHITECTURE_arm64ec there is easily missing elsewhere, and
# then no stretch with a loop or a division ever matches. <name>.list beside a recording has the program's address of each block, in order, for jumps from one to another.
def aim(data, p):
    """Where the jump at p goes, when a block begins there, or the address of the program's code when it goes to FEX's stub for that: (place, None) or (None, address)"""
    d = distance(int(data[p]))
    q = p + d[0] if d else -1
    if not 0 <= q < len(data) - 8:
        return None
    if data[q] == 0x14000002 and data[q + 1] & 0xfffffc1f == 0xd61f0000 and data[q + 3] & 0xfffffc1f == 0xd63f0000:
        return None, int(data[q + 6]) | int(data[q + 7]) << 32
    return (q, None) if data[q] & 0x9f00001f == 0x1000000a else None


def table(files, at, ip, t, single, usable, head):
    """The code, for `at` bytes behind the first piece, and what pieces.cpp needs to find it"""
    found, numbers, places, known, aims = [], {}, {}, {}, []  # each stretch once: only the numbers of others like it differ
    for f in files:
        data = np.fromfile(f, "<u4", count=os.path.getsize(f) // 4)
        programs = np.fromfile(f[:-len("..ec.runs")] + ".list", "<u8").tolist() if os.path.exists(f[:-len("..ec.runs")] + ".list") else []
        starts = np.flatnonzero(data == 0x10ffffea).tolist()  # each of FEX's blocks has one, and they are in the order of the list
        known[f] = dict(zip(programs, starts)) if len(programs) == len(starts) else {}
        same_ = {}
        for ws, where, ways in stretches(data, usable):
            number = same_.get(ws)
            if number is None:
                full = 0
                for i in range(len(ws)):
                    full = step(full, same(ws, i, True))
                number = same_[ws] = numbers.setdefault((len(ws), full), len(found))
                if number == len(found):
                    ways = [way for way in ways if way < len(ws) or head and lands(ws[-1], ip, t)]
                    found.append((ws, ways, full))
                    aims.append({i: (f, a) for i, w in enumerate(ws) for a in [aim(data, where + i)] if a and head and not (distance(w) and 0 <= i + distance(w)[0] < len(ws))})
            for n, way in enumerate(found[number][1]):
                if way < len(ws) and ws[way] & 0x9f00001f == 0x1000000a:
                    places.setdefault((f, where + way), (number, n))
    code, rows, counts, entries, words, offsets, sure = [], [], bytearray(), [], 0, {}, 0
    for number, (ws, ways, full) in enumerate(found):
        front = [way for way in ways[1:] if not lands(ws[way - 1], ip, t)]
        begin = at + 4 * len(code) + 8 * len(front)
        goals = {}
        for i, (f, (place, program)) in aims[number].items():
            goal = places.get((f, known[f].get(program) if place is None else place))
            if goal:
                goals[i] = goal
        made = native(ws, begin, ip, t, single, head, goals)
        if not made:
            continue
        sure += len(goals)
        for n, way in enumerate(front):  # sub position, #16 * way; b
            code += [0xd1000000 | 16 * way << 10 | ip << 5 | ip, 0]
        for n, way in enumerate(front):
            here = begin - 8 * len(front) + 8 * n + 4
            code[(here - at) // 4] = 0x14000000 | (begin + 4 * sum(made[1][:way]) - here) // 4 & 0x3ffffff
        code += made[0]
        n = next(n for n in SEEDS if n <= len(ws))
        seed = n
        for i in range(n):
            seed = step(seed, same(ws[:n], i, False))
        rows.append((seed >> 32, full & 0xffffffff, full >> 32, len(ws) | len(ways) << 16, begin, len(counts), len(entries), begin - 8 * len(front)))
        counts += bytes(made[1])
        mine = [way | (2 * front.index(way) if way in front else 2 * len(front) + made[2].get(way, 0)) << 8 for way in ways]
        for n, e in enumerate(mine):
            offsets[number, n] = begin - 8 * len(front) + 4 * (e >> 8)
        entries += mine
        words += len(ws)
    for n, w in enumerate(code):
        if type(w) is tuple:
            to, here = offsets.get(w[1:]), at + 4 * n
            if to is None:  # without code: what is compared will differ
                to = here
            pages = (to >> 12) - (here >> 12)  # the first piece is at the start of a page
            code[n] = {"page": 0x9000000b | (pages & 3) << 29 | (pages >> 2 & 0x7ffff) << 5, "low": 0x9100016b | (to & 4095) << 10, "b": 0x14000000 | (to - here) // 4 & 0x3ffffff}[w[0]]
    print("%d jumps straight to another stretch" % sure)
    alike = {}
    for r in rows:
        alike[r[0]] = alike.get(r[0], 0) + 1
    print("at most %d with the same look-up, %.1f on average" % (max(alike.values(), default=0), sum(n * n for n in alike.values()) / max(len(rows), 1)))
    size = 16
    while size < len(rows) * 2:
        size *= 2
    slots = [0] * size
    for i, r in enumerate(rows):
        k = r[0] & size - 1
        while slots[k]:
            k = k + 1 & size - 1
        slots[k] = i + 1
    pad = lambda b: struct.unpack("<%dI" % ((len(b) + 3) // 4), bytes(b) + bytes(-len(b) % 4))
    print("%d stretches of %d words, %d words of code" % (len(rows), words, len(code)))
    head = [len(rows), size, at, (len(counts) + 3) // 4]
    return code, head + [x for r in rows for x in r] + slots + list(pad(counts)) + entries
