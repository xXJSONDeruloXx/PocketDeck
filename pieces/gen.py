"""Ready-made pieces of ARM64 code, for running FEX's output where no new code may be made.

gen.py <out.S> <most sequences> [--ios] <32|64|ec>=<file with code words, 0 between runs> ...
--ios: nothing with x18, which iOS does not keep. Needs capstone.
Other words run too, only slower: see kinds.py.

FEX's code stays data. Each of its instructions has a cell: the piece that does it, and a number the piece may need. A piece is the
instruction itself and a jump to the piece of the next cell, so FEX's registers and flags are the real ones. Only two are taken from FEX: the
position (a cell's address) and a scratch register. See pieces.cpp.
"""
import itertools
import os
import re
import struct
import sys

import numpy as np

import kinds
import long

REGISTERS = {32: (29, 17), 64: (23, 24), "ec": (24, 17), "mac": (28, 17)}  # position, scratch; also in pieces.cpp and Arm64Emitter.cpp. ec: 64-bit programs, with the registers of ARM64EC
LONGEST = 6
OWN = {}  # "mac" is code that nobody made for this: it has a use for these two as well. What they hold for it is in the thread's own memory, at these places.
SLOTS = {17: 4000, 28: 4008}
HEADS = {"ec": (0xf900038a, 0xb945eb8b, 0x3400004b)}  # what FEX has where a call returns to, behind adr x10: str x10, [x28]; ldr w11, <whether to stop>; cbz w11, 2 words on
HEAD = []  # of the pieces being made. With it, each call and each return of the program is one of the processor's as well, which then knows where a return goes.
COND = "eq ne hs lo mi pl vs vc hi ls ge lt gt le al nv".split()


def is_control(w):
    return (w & 0x7c000000 == 0x14000000 or w & 0xfe000000 == 0x54000000 or w & 0x7c000000 == 0x34000000 or w & 0xfe000000 == 0xd6000000)


def goes_on(w):
    """A jump that is not always taken"""
    return w & 0xfe000000 == 0x54000000 or w & 0x7c000000 == 0x34000000


def key(w):
    """The word without the number that the cell has instead. pieces.cpp has the same function, and the number."""
    if w & 0x7c000000 == 0x14000000:  # b, bl
        return w & 0xfc000000
    if w & 0xff000000 == 0x54000000:  # b.cond, bc.cond
        return w & 0xff00000f
    if w & 0x7e000000 == 0x34000000:  # cbz
        return w & 0xff00001f
    if w & 0x7e000000 == 0x36000000:  # tbz
        return w & 0xfff8001f
    if w & 0x1f000000 == 0x10000000 or w & 0x1f800000 == 0x12800000 and w >> 29 & 3 in (0, 2):  # adr, adrp, movn, movz: a number in a register
        return 0x10000000 | w & 31
    if w & 0x7f800000 == 0x72800000:  # movk
        return w & 0xffe0001f
    if w & 0x1f800000 == 0x11000000:  # add, sub
        return w & 0xff8003ff
    if w & 0x1f800000 == 0x12000000 and not (w & 31 == 31 and w >> 29 & 3 != 3):  # logic
        return w & 0xff8003ff
    if w & 0x3b000000 == 0x39000000 and w & 0x3ffc00:  # load and store, offset
        return w & 0xffc003ff
    if w & 0x3b200c00 == 0x38000000:
        return w & 0xffe003ff
    if w & 0x3f200c00 == 0x19000000 and w & 0x1ff000:  # ldapur, stlur
        return w & 0xffe003ff
    if w & 0x3b800000 == 0x29000000 and w & 0x3f8000:  # pairs
        return w & 0xffc07fff
    if w & 0x3b000000 == 0x18000000:  # from the constants beside the code
        return w & 0xff00001f
    return w


def dp(base, d, n, m):
    return " .long 0x%x" % (base | m << 16 | n << 5 | d)


def body(k, at, ip, t):
    """The instruction for a key, with its number at [ip, #at + 8]. A list of lines, or None if there is no piece for it."""
    d, n = k & 31, k >> 5 & 31
    number = " ldr x%d, [x%d, #%d]" % (t, ip, at + 8)
    if k & 0xffffffe0 == 0x10000000:
        return [" ldr x%d, [x%d, #%d]" % (d, ip, at + 8)]
    if k & 0xffc00000 == 0x72c00000:
        return None  # a constant beside the code, no instruction
    if k & 0x7f800000 == 0x72800000:
        return [number, " bfi x%d, x%d, #%d, #16" % (d, t, (k >> 21 & 3) * 16)] if k >> 31 else [number, " bfi w%d, w%d, #%d, #16" % (d, t, (k >> 21 & 3) * 16)]
    if k & 0x1f800000 == 0x11000000:
        if d != 31 and n != 31:
            return [number, dp(k & 0xe0000000 | 0x0b000000, d, n, t)]
        return [number, dp(k & 0xe0000000 | 0x0b200000 | (3 if k >> 31 else 2) << 13, d, n, t)]
    if k & 0x1f800000 == 0x12000000 and not (d == 31 and k >> 29 & 3 != 3):  # with sp it is a piece of its own
        return [number, dp(k & 0xe0000000 | 0x0a000000, d, n, t)]
    if k & 0x3b000000 == 0x39000000 and k & 0x3ffc00 == 0 or k & 0x3b200c00 == 0x38000000:
        if k & 0x3b000000 == 0x39000000 and k not in LOOSE:
            return [" .long 0x%x" % k]
        return [number, dp(k & 0xfec00000 | 0x38206800, d, n, t)]
    if k & 0x3f200c00 == 0x19000000 and k in LOOSE:
        return [number, " add x%d, %s, x%d" % (t, "sp" if n == 31 else "x%d" % n, t) if n != 31 else " add x%d, sp, x%d" % (t, t), " .long 0x%x" % (k & ~(31 << 5) | t << 5)]
    if k & 0x3b800000 == 0x29000000 and k in LOOSE:
        return [number, " add x%d, %s, x%d" % (t, "sp" if n == 31 else "x%d" % n, t), " .long 0x%x" % (k & ~(31 << 5) | t << 5)]
    if k & 0x3b000000 == 0x18000000:
        size, v = k >> 30, k >> 26 & 1
        if size == 3:
            return []  # prefetch
        name = "sdq"[size] + str(d) if v else ("w%d", "x%d", "x%d")[size] % d
        return [number, " %s %s, [x%d]" % ("ldrsw" if size == 2 and not v else "ldr", name, t)]
    return [" .long 0x%x" % k]


IOS = "--ios" in sys.argv


def usable(k):
    """Whether it is an instruction, and one for iOS"""
    i = next(A64.disasm_lite(struct.pack("<I", k), 0), None)
    return i is not None and not re.search(r"\b[xw]18\b", i[3])


LOOSE = set()  # the keys that stand for words with another number


def native(t, r, label):
    """To label when x<r> is not in FEX's code."""
    return [" adrp x%d, SYM(pieces_arena)" % t, " ldr x%d, [x%d, OFF(pieces_arena)]" % (t, t), " sub x%d, x%d, x%d" % (t, r, t), " lsr x%d, x%d, #ARENA_BITS" % (t, t), " cbnz x%d, %s" % (t, label)]


def shift(r):
    return [" adrp x%d, SYM(pieces_shift)" % r, " ldr x%d, [x%d, OFF(pieces_shift)]" % (r, r)]


def load(d, r):
    """What the program has in one of ours"""
    return [" mrs x%d, tpidrro_el0" % d, " and x%d, x%d, #0xfffffffffffffff8" % (d, d), " ldr x%d, [x%d, #%d]" % (d, d, OWN[r])]


def own_control(k, at, ip, t):
    """control() for "mac", where that differs: with a register of ours, or on to native code. None: it does not."""
    go = [" ldr x%d, [x%d, #%d]!" % (t, ip, at + 16), " br x%d" % t]
    jump = [" ldr x%d, [x%d, #%d]" % (ip, ip, at + 8), " ldr x%d, [x%d]" % (t, ip), " br x%d" % t]
    here = [" ldr x%d, [x%d]" % (t, ip), " br x%d" % t]
    to = lambda: shift(t) + [" add x%d, x%d, x%d, lsl #2" % (ip, t, ip)] + here
    # Native code that was jumped to returns to where the program would have: that may be native itself, when it was called from there.
    after = [" mov x%d, x30" % ip, " adr x30, 2f"], ["2:"] + native(t, ip, "3f") + to() + ["3: ret x%d" % ip]
    if k & 0x7c000000 == 0x34000000 and k & 31 in OWN:
        test = control(k & ~31 | t, at, ip, t, ours=False)
        return load(t, k & 31) + test
    if k & 0xff9ffc1f != 0xd61f0000 or k >> 21 & 3 > 2:
        return None
    r, kind = k >> 5 & 31, k >> 21 & 3
    if r not in OWN:
        if kind or r == 30:
            return None if r != 30 or kind else control(0xd65f0000 | r << 5, at, ip, t)
        return native(t, r, "1f") + shift(ip) + [" add x%d, x%d, x%d, lsl #2" % (ip, ip, r)] + here + ["1:"] + after[0] + [" br x%d" % r] + after[1]
    if kind == 1:
        return ([" mov x30, x%d" % ip] + load(ip, r) + native(t, ip, "1f") + shift(t) +
                [" sub x30, x30, x%d" % t, " lsr x30, x30, #2", " add x30, x30, #%d" % (at // 4 + 4), " add x%d, x%d, x%d, lsl #2" % (ip, t, ip)] + here +
                ["1: mov x%d, x%d" % (t, ip), " mov x%d, x30" % ip, " blr x%d" % t] + go)
    out = load(ip, r) + native(t, ip, "1f") + to()
    if kind == 2:
        return out + ["1: ret x%d" % ip]
    return out + ["1: mov x%d, x%d" % (t, ip)] + after[0] + [" br x%d" % t] + after[1]


def lands(k, ip, t):
    """Whether it is a call whose return the processor is to know: then what comes back jumps right behind a bl in the piece. pieces.cpp knows where that is."""
    return k & 0xfc000000 == 0x94000000 or k & 0xfffffc1f == 0xd63f0000 and k >> 5 & 31 not in (ip, t, 30, 31)


def landing(ip, t):
    """A call for the processor only, and behind it what the program does when it returns: the four words of HEAD, with their first cell in x<ip>"""
    return [" bl 21f", " ldr x10, [x%d, #8]" % ip, " .long 0x%x" % HEAD[0], " .long 0x%x" % HEAD[1], " cbz w11, 22f", " ldr x%d, [x%d, #64]!" % (t, ip), " br x%d" % t,
            "22:", " ldr x%d, [x%d, #80]!" % (t, ip), " br x%d" % t, "21:"]


def control(k, at, ip, t, out=None, ours=True):
    """How the piece ends for a jump, at cells after its first one. out: a label for the jump, when the piece goes on where it is not taken."""
    go = [" ldr x%d, [x%d, #%d]!" % (t, ip, at + 16), " br x%d" % t]
    jump = [" ldr x%d, [x%d, #%d]" % (ip, ip, at + 8), " ldr x%d, [x%d]" % (t, ip), " br x%d" % t]
    here = [" ldr x%d, [x%d]" % (t, ip), " br x%d" % t]
    if out:
        lines = control(k, at, ip, t)
        n = next(i for i, line in enumerate(lines) if line[-2:] == "1f")
        return lines[:n] + [lines[n][:-2] + "%df" % out], ["%d:" % out] + jump
    if OWN and ours:
        lines = own_control(k, at, ip, t)
        if lines:
            return lines
    if k & 0xfc000000 == 0x14000000:
        return jump
    if k & 0xfc000000 == 0x94000000:
        return (landing(ip, t) if HEAD else []) + shift(30) + [" sub x30, x%d, x30" % ip, " lsr x30, x30, #2", " add x30, x30, #%d" % (at // 4 + 4)] + jump
    if k & 0xff000010 == 0x54000000:
        return [" b.%s 1f" % COND[k & 15]] + go + ["1:"] + jump
    if k & 0x7e000000 == 0x34000000:
        return [" %s %s%d, 1f" % (("cbz", "cbnz")[k >> 24 & 1], "wx"[k >> 31], k & 31)] + go + ["1:"] + jump
    if k & 0x7e000000 == 0x36000000:
        return [" %s x%d, #%d, 1f" % (("tbz", "tbnz")[k >> 24 & 1], k & 31, k >> 31 << 5 | (k >> 19 & 31))] + go + ["1:"] + jump
    if k & 0xff9ffc1f == 0xd61f0000 and k >> 21 & 3 < 3:
        r, kind = k >> 5 & 31, k >> 21 & 3
        out = native(t, r, "1f")
        if kind == 1:  # blr
            out += landing(ip, t) if HEAD and lands(k, ip, t) else []
            out += [" add x%d, x%d, #%d" % (t, ip, at)] + shift(ip) + [" sub x%d, x%d, x%d" % (t, t, ip), " add x%d, x%d, x%d, lsl #2" % (ip, ip, r), " lsr x%d, x%d, #2" % (t, t), " add x30, x%d, #4" % t] + here
            return out + ["1: blr x%d" % r] + go
        out += shift(ip) + [" add x%d, x%d, x%d, lsl #2" % (ip, ip, r)] + (here if kind != 2 or not HEAD else [here[0], " ret x%d" % t])
        if kind == 2:
            return out + ["1: ret x%d" % r]
        # br to native code: it returns to x30, which is in FEX's code.
        if r == 30:
            return out + ["1: brk #0x70"]
        return out + ["1:"] + shift(ip) + [" add x%d, x%d, x30, lsl #2" % (ip, ip), " adr x30, 2f", " br x%d" % r, "2:"] + here
    return None


def hashed(rows, fold=True):
    """The rows where Map in pieces.cpp looks for them by their first two numbers, all in one list. The fourth is never 0."""
    size = 16
    while size < len(rows) * 4 // 3:
        size *= 2
    out = [0] * (4 * size)
    for row in rows:
        h = ((row[0] << 32 | row[1]) * 0x9E3779B97F4A7C15 >> 32) & 0xffffffff
        at = (h ^ (h >> 16) if fold else h) & (size - 1)
        while out[4 * at + 3]:
            at = (at + 1) & (size - 1)
        out[4 * at:4 * at + 4] = row
    return out


def common(bits):
    """Jumps, and what every program has: all of them are here, so that only plain instructions can be missing."""
    ip, t = REGISTERS[bits]
    regs = [r for r in range(32) if (r not in (ip, t) or r in OWN) and not (IOS and r == 18)]
    yield 0x14000000
    yield 0x94000000
    for c in range(16):
        yield 0x54000000 | c
    for r in regs:
        for k in (0x34000000, 0x35000000, 0xb4000000, 0xb5000000):
            yield k | r
        for bit in range(64):
            for op in (0x36000000, 0x37000000):
                yield op | bit >> 5 << 31 | (bit & 31) << 19 | r
        if r in OWN:
            for k in (0xd61f0000, 0xd63f0000, 0xd65f0000):
                yield k | r << 5
            continue
        for k in (0xd53b4200, 0xd51b4200, 0xd53b4400, 0xd51b4400, 0xd53b4420, 0xd51b4420, 0xd53bd040, 0xd53bd060):  # nzcv, fpcr, fpsr, the thread's own
            yield k | r
        if r != 31:
            for k in (0xd53be000, 0xd53be040, 0xd53be0c0, 0xd53b2400, 0xd53b2420, 0xd50b7420, 0xd50b7a20, 0xd50b7b20, 0xd50b7c20, 0xd50b7e20):  # the clocks, rndr, dc
                yield k | r
            yield 0x10000000 | r
            for k in (0xd61f0000, 0xd63f0000, 0xd65f0000):
                yield k | r << 5


def often(run, last, keys, most):
    """The sequences that save the most jumps. run: the number of each word's piece, 0 for none; last: where a sequence must end."""
    n, found = len(run), []
    names, good = run.astype("u8"), (run != 0) & ~last
    if n < 2:
        return []
    for length in range(2, min(n, LONGEST) + 1):
        at = np.flatnonzero(good[:n - length + 1] & (run[length - 1:] != 0))
        # The number of all but its last word, and that word: numbered again, they name the sequence
        _, first, name, count = np.unique(names[at] << np.uint64(32) | run[at + length - 1], return_index=True, return_inverse=True, return_counts=True)
        some = np.flatnonzero(count > 2)
        found.append(np.stack([count[some] * (length - 1), np.full(len(some), length), at[first[some]]]))
        names, good = np.zeros(n, "u8"), np.zeros(n, bool)
        names[at], good[at] = name + 1, ~last[at + length - 1]
    saved, length, at = np.concatenate(found, axis=1)
    best = np.lexsort((at, length, -saved))[:most]
    return [tuple(keys[i - 1] for i in run[a:a + l].tolist()) for a, l in zip(at[best].tolist(), length[best].tolist())]


def uses(run, joined, n):
    """How often each of n pieces is used when the code runs from its beginning to its end, as pieces.cpp chooses them. joined: (piece, piece of the next word, both, length)"""
    piece, length = run.copy(), np.ones(len(run), "u4")
    at, longest = np.flatnonzero(run), piece.astype("u8")
    for l in range(2, LONGEST + 1):
        rows = np.array(sorted((a << 32 | b, i) for a, b, i, m in joined if m == l), "u8").reshape(-1, 2)
        at = at[at < len(run) - l + 1]
        if not len(rows) or not len(at):
            break
        want = longest[at] << np.uint64(32) | run[at + l - 1]
        row = np.minimum(np.searchsorted(rows[:, 0], want), len(rows) - 1)
        good = rows[row, 0] == want
        at = at[good]
        longest[at] = rows[row[good], 1]
        piece[at], length[at] = longest[at], l
    steps, i, taken = length.tolist(), 0, []
    while i < len(steps):
        taken.append(i)
        i += steps[i]
    return np.bincount(piece[taken], minlength=n).tolist()


def main():
    most = int(sys.argv[2])
    out = ["#ifdef __APPLE__", "#define SYM(x) _##x@PAGE", "#define OFF(x) _##x@PAGEOFF", "#define NAME(x) _##x", "#define DATA .section __TEXT,__const", "#else",
           "#define SYM(x) x", "#define OFF(x) :lo12:x", "#define NAME(x) x", "#ifdef _WIN32", "#define DATA .section .rdata", "#else", "#define DATA .section .rodata", "#endif", "#endif",
           "#define ARENA_BITS %d" % (27 if any(a.startswith("mac=") for a in sys.argv) else 28), ".text"]
    tables = []
    for arg in sys.argv[4 if IOS else 3:]:
        bits, files = arg.split("=")
        bits = int(bits) if bits.isdigit() else bits
        ip, t = REGISTERS[bits]
        OWN.clear()
        OWN.update(SLOTS if bits == "mac" else {})
        HEAD[:] = HEADS.get(bits, ())
        words = np.concatenate([part for f in files.split(",") for part in (np.fromfile(f, "<u4", count=os.path.getsize(f) // 4), np.zeros(1, "<u4"))])
        different, where = np.unique(words, return_inverse=True)
        different = different.tolist()
        keys = [key(w) if w else 0 for w in different]
        if IOS:
            bad = {k for k in set(keys) if k and not usable(k)}
            keys = [0 if k in bad else k for k in keys]
        # A load without an offset stays as it is unless others with the same key have one.
        LOOSE.clear()
        for w, k in zip(different, keys):
            if k != w:
                LOOSE.add(k)
        single = {}
        known = kinds.kinds(sorted(set(keys) - {0}), key)
        # The program's registers in every combination, as no recording has them all
        others = sorted(k for k in kinds.relatives(sorted(set(keys) - {0}), known, bits) - set(keys) if kinds.text(k))
        LOOSE.update(k for k in others if k & 0x3b000000 == 0x39000000 or k & 0x3f200c00 == 0x19000000 or k & 0x3b800000 == 0x29000000)
        for k in list(common(bits)) + sorted(set(keys)) + others:
            if k and k not in single:
                code = control(k, 0, ip, t) if is_control(k) else body(k, 0, ip, t)
                if code is not None:
                    single[k] = code
        if OWN:  # the slower way knows where theirs is
            for k in [k for k in single if not is_control(k) and re.search(r"\b[xw](17|28)\b", next(A64.disasm_lite(struct.pack("<I", k), 0), " " * 4)[3])]:
                del single[k]
        ids = {k: i + 1 for i, k in enumerate(single)}
        # Sequences: what they save is how often they occur times the jumps they do without. Only a jump that is not always taken may be before the end.
        run = np.array([ids.get(k, 0) for k in keys], "u4")[where]
        chosen = often(run, np.array([k in ids and is_control(k) and not goes_on(k) for k in keys])[where], list(ids), most)
        # Each prefix of a sequence is one too, so that pieces.cpp can go on from one to the next.
        every = {}
        for s in chosen:
            for n in range(2, len(s) + 1):
                every.setdefault(s[:n], None)
        p = "p32_" if bits == 32 else "p64_"
        out += [".p2align 12", ".globl NAME(%sfirst)" % p, "NAME(%sfirst):" % p]
        marks = []  # where each instruction begins, 1 added for the first of a piece
        starts = {}  # where each piece does
        size = 0  # so far; the assembler takes minutes to work these out from labels

        def add(lines):
            nonlocal size
            out.extend(lines)
            size += 4 * sum(line.split(":")[-1].strip() != "" if line[0] != " " else 1 for line in lines)

        def piece(i, ks):
            starts[i] = size
            exits = []  # after the end, so that nothing jumps where the program does not. They have no marks: nothing there can fault.
            for n, k in enumerate(ks):
                marks.append(size + (n == 0))
                if HEAD and lands(k, ip, t):  # a call is one piece for all, as what comes back has to know where
                    if n:
                        add([" add x%d, x%d, #%d" % (ip, ip, 16 * n)])
                        marks.append(size + 1)
                        add([" b %scall_%x" % (p, k)] + exits)
                        return
                    out.append("%scall_%x:" % (p, k))
                if is_control(k) and n == len(ks) - 1:
                    add(control(k, 16 * n, ip, t) + exits)
                    return
                if is_control(k):
                    line, way = control(k, 16 * n, ip, t, 11 + n)
                    add(line)
                    exits += way
                else:
                    add(body(k, 16 * n, ip, t))
            add([" ldr x%d, [x%d, #%d]!" % (t, ip, 16 * len(ks)), " br x%d" % t] + exits)
        sequence = {s: len(ids) + n + 1 for n, s in enumerate(every)}
        # Those that are used most lie together: a jump to one that is not in the processor's caches costs twice as much.
        content = [None] + [[k] for k in ids] + list(sequence)
        used = uses(run, [(ids[s[0]] if len(s) == 2 else sequence[s[:-1]], ids[s[-1]], i, len(s)) for s, i in sequence.items()], len(content))
        for i in sorted(range(1, len(content)), key=lambda i: (i != 1, -used[i], i)):
            piece(i, content[i])
        # Whole stretches of known code: see long.py
        known_files = [f for f in os.environ.get({"ec": "PIECES_LONG", 32: "PIECES_LONG_32"}.get(bits, "none"), "").split(",") if f]
        add([" nop"] * (-size // 4 % 4))
        stretch, long_table = long.table(known_files, size, ip, t, {k: starts[ids[k]] for k in ids if is_control(k)}, usable, HEAD)
        for lines, some in itertools.groupby(stretch, lambda w: type(w) is str):
            some = list(some)
            out += some if lines else [" .long " + ", ".join(map(str, some[at:at + 16])) for at in range(0, len(some), 16)]
        size += 4 * len(stretch)
        pieces = size
        # What gives a word without a piece its own, the way in, and the way back to a cell
        # A thread that comes from a Windows program may have its stack 8 bytes off, which no access through sp allows.
        kept = "0x310" if OWN else "0xb30"  # Mac code has something of its own right below the stack pointer
        save = [" sub x%d, sp, #0xb40" % t, " and x%d, x%d, #~15" % (t, t), " str x0, [x%d]" % t, " mov x0, sp", " mov sp, x%d" % t, " str x0, [sp, #%s]" % kept, " str x1, [sp, #8]"]
        save += [" stp x%d, x%d, [sp, #%d]" % (r, r + 1, 8 * r) for r in range(2, 30, 2)] + [" str x30, [sp, #240]"]
        save += [" mrs x0, nzcv", " str x0, [sp, #248]"] + [" stp q%d, q%d, [sp, #%d]" % (r, r + 1, 256 + 16 * r) for r in range(0, 32, 2)]
        load = [" ldr x0, [sp, #248]", " msr nzcv, x0"] + [" ldp q%d, q%d, [sp, #%d]" % (r, r + 1, 256 + 16 * r) for r in range(0, 32, 2)]
        load += [" ldp x%d, x%d, [sp, #%d]" % (r, r + 1, 8 * r) for r in range(0, 30, 2)] + [" ldr x30, [sp, #240]", " ldr x%d, [sp, #%s]" % (t, kept), " mov sp, x%d" % t]
        again = [" ldr x%d, [x%d]" % (t, ip), " br x%d" % t]
        out += [".p2align 4", ".globl NAME(%sother)" % p, "NAME(%sother):" % p] + save + [" mov x0, x%d" % ip, " bl NAME(pieces_other)"] + load + again
        out += [".globl NAME(%sresume)" % p, "NAME(%sresume):" % p] + again
        # enter(x0, x1, cell): FEX's code saves everything but these itself
        out += [".globl NAME(%senter)" % p, "NAME(%senter):" % p, " stp x29, x30, [sp, #-32]!", " stp x23, x24, [sp, #16]", " mov x%d, x2" % ip, " adr x30, 1f"] + again + [
                "1: ldp x23, x24, [sp, #16]", " ldp x29, x30, [sp], #32", " ret"]
        out += [".globl NAME(%send)" % p, "NAME(%send):" % p]
        if bits == "ec":  # where Module.S goes with the CPU area in x17, which FEX then expects in x16: see enterEc in pieces.cpp
            for i, name in enumerate(("pieces_enter_ec", "pieces_fill_ec")):
                out += [".globl NAME(%s)" % name, "NAME(%s):" % name, " mov x16, x17", " adrp x%d, SYM(pieces_ec)" % ip, " add x%d, x%d, OFF(pieces_ec)" % (ip, ip), " ldr x%d, [x%d, #%d]" % (ip, ip, 8 * i)] + again
        # Each kind of instruction once, and what goes around it: see kinds.py
        out += [".p2align 4", ".globl NAME(%skinds)" % p, "NAME(%skinds):" % p]
        size, table, combinations = 0, [], set()
        next_ = [" ldr x%d, [x%d, #16]!" % (t, ip), " br x%d" % t]
        kept = set(LOOSE)
        for (k, mask), info in known.items():
            LOOSE.add(k)
            code = body(k, 0, ip, t)
            if code is None:
                continue
            table.append((k, mask, size, info | len(code) << 17))
            combinations.add(kinds.used(info, mask))
            add(code + next_)
        LOOSE.clear()
        LOOSE.update(kept)
        combinations, helpers = sorted(combinations), []
        for code in kinds.steps(ip, t, combinations, IOS, OWN):
            helpers.append(0xffffffff if code is None else size)
            if code:
                add(code if code[-1][:4] == " br " else code + next_)
        out += [".globl NAME(%skindsend)" % p, "NAME(%skindsend):" % p]
        print("%s-bit: %d pieces, %d sequences, %d kinds, %d words of code read" % (bits, len(ids), len(sequence), len(table), len(words)))
        plain = lambda k: k not in LOOSE and (k & 0x3b000000 == 0x39000000 or k & 0x3f200c00 == 0x19000000 or k & 0x3b800000 == 0x29000000)
        singles = hashed([(k, 0, starts[i] | plain(k) << 31, i) for k, i in ids.items()])
        joined = hashed([(ids[s[0]] if len(s) == 2 else sequence[s[:-1]], ids[s[-1]], starts[i], i) for s, i in sequence.items()], fold=False)
        table = hashed(table)
        lines = [".p2align 3", ".globl NAME(%stable)" % p, "NAME(%stable):" % p, " .long %d, %d, %d, %d, %d, %d, %d, %d" % (len(singles) // 4, len(joined) // 4, len(marks), (pieces + 15) // 16 * 16 + 2, len(table) // 4, size, len(helpers), len(combinations))]
        lines += [" .long " + ", ".join(map(str, some[at:at + 16])) for some in (singles, joined, table, helpers, combinations, marks) for at in range(0, len(some), 16)]
        lines += [".p2align 3", ".globl NAME(%slong)" % p, "NAME(%slong):" % p] + [" .long " + ", ".join(map(str, long_table[at:at + 16])) for at in range(0, len(long_table), 16)]
        tables += lines
    # Room behind all code of the file, for the instructions that fexwasm/wine/signed.py moves there
    out += ["#ifdef _WIN32", '.section .text$zz,"xr"', ".fill 4096, 4, 0xd4201b80", "#endif"]
    out += ["DATA"] + tables
    if True:
        out += ["#if defined(__linux__) && defined(__ELF__)", ".section .note.GNU-stack,\"\",%progbits", "#endif"]
    open(sys.argv[1], "w", newline="\n").write("\n".join(out) + "\n")


if IOS or os.environ.get("PIECES_LONG") or os.environ.get("PIECES_LONG_32"):
    import capstone
    A64 = capstone.Cs(capstone.CS_ARCH_ARM64, capstone.CS_MODE_ARM)
if __name__ == "__main__":
    main()
