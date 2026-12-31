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


def stretches(words, usable):
    """(words, the entries) for each"""
    seen, good = set(), {}
    ends = np.flatnonzero(words == 0).tolist() + [len(words)]
    at = 0
    for end in ends:
        span, at = words[at:end].tolist(), end + 1
        while len(span) >= LEAST:
            n = 0  # up to a word that is no instruction, or the stub of a jump that FEX changes later
            while n < len(span):
                w = span[n]
                if w not in good:
                    good[w] = usable(w)
                if not good[w] or w == 0x14000002 and n + 1 < len(span) and span[n + 1] & 0xfffffc1f == 0xd61f0000:
                    break
                n += 1
            block, span = span[:n], span[n + 1:]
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
                    if len(ws) >= LEAST and ws not in seen and begins(block, i):
                        seen.add(ws)
                        yield ws, sorted({0} | {k - i for k in inside if i < k < stop} | {k for k in range(1, len(ws)) if ws[k] == 0x10ffffea or ws[k - 1] & 0xfffffc1f == 0xd63f0000 or ws[k - 1] & 0xfc000000 == 0x94000000})
                    i = stop


def native(ws, at, ip, t, single):
    """The code of a stretch at this offset: a list of words, and how many each word has. None: something in it has no piece."""
    out, counts, jumps, later = [], [], [], []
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
                out += [ldr(ip, i)] + go
            else:
                jumps.append((len(out), w & ~d[1], ~len(later), d[1]))
                later.append([ldr(ip, i)] + go)
                out.append(0)
        elif w & 0xfc000000 == 0x94000000 or w & 0xfe000000 == 0xd6000000:
            k = w & 0xfc000000 if d else w
            if k not in single:
                return None
            out += to(i) if i else []
            out.append(0x14000000 | (single[k] - at - 4 * len(out)) // 4 & 0x3ffffff)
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
    return out, counts


def table(files, at, ip, t, single, usable):
    """The code, for `at` bytes behind the first piece, and what pieces.cpp needs to find it"""
    code, rows, counts, entries, words, seen = [], [], bytearray(), bytearray(), 0, set()
    for f in files:
        data = np.fromfile(f, "<u4", count=os.path.getsize(f) // 4)
        for ws, ways in stretches(data, usable):
            full = 0
            for i in range(len(ws)):
                full = step(full, same(ws, i, True))
            if (len(ws), full) in seen:  # only its numbers are others
                continue
            seen.add((len(ws), full))
            begin = at + 4 * len(code) + 8 * (len(ways) - 1)
            made = native(ws, begin, ip, t, single)
            if not made:
                continue
            for n, way in enumerate(ways[1:]):  # sub position, #16 * way; b
                code += [0xd1000000 | 16 * way << 10 | ip << 5 | ip, 0]
            for n, way in enumerate(ways[1:]):
                here = begin - 8 * (len(ways) - 1) + 8 * n + 4
                code[(here - at) // 4] = 0x14000000 | (begin + 4 * sum(made[1][:way]) - here) // 4 & 0x3ffffff
            code += made[0]
            n = next(n for n in SEEDS if n <= len(ws))
            seed = n
            for i in range(n):
                seed = step(seed, same(ws[:n], i, False))
            rows.append((seed >> 32, full & 0xffffffff, full >> 32, len(ws) | len(ways) << 16, begin, len(counts), len(entries), 0))
            counts += bytes(made[1])
            entries += bytes(ways)
            words += len(ws)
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
    return code, head + [x for r in rows for x in r] + slots + list(pad(counts)) + list(pad(entries))
