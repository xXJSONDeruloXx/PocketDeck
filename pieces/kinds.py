"""The instructions for words that have no piece of their own: each kind once, with registers of its own choice. See Plan in pieces.cpp."""
import itertools
import re
import struct

import capstone

A64 = capstone.Cs(capstone.CS_ARCH_ARM64, capstone.CS_MODE_ARM)
FIELDS = (0, 5, 16, 10)  # where a register's number may be: d, n, m, a
OURS = (8, 12, 4, 20)    # the register in the place of each; vector ones may be the first of up to four, others of two
XS, VS = (8, 9, 12, 13, 4, 5, 20), (8, 9, 10, 11, 12, 13, 14, 15, 4, 5, 6, 7, 20)  # all of them
FRAME = 0x510  # what they were is kept below the stack pointer: first those of XS, a new stack pointer, those of VS. The rest is for words that store there.


def text(w):
    i = next(A64.disasm_lite(struct.pack("<I", w), 0), None)
    return i and (i[2], i[3])


def put(w, field, r):
    return w & ~(31 << FIELDS[field]) | r << FIELDS[field]


def by_constant(w):
    """ld1 to ld4 and st1 to st4 that move the base by their size: 31 is no register there"""
    return w & 0xbe800000 == 0x0c800000 and w >> 16 & 31 == 31


def is_register(w, field):
    if w >> 19 == 0xd500 >> 3 or field == 2 and by_constant(w):  # hints and barriers
        return False
    found = False
    for a, b in ((4, 6), (8, 10), (24, 26)):  # even, for the pairs
        s, t = text(put(w, field, a)), text(put(w, field, b))
        if not s or not t:
            continue
        if s[0] != t[0]:
            return False
        s, t = re.findall(r"[a-z0-9_#.-]+", s[1]), re.findall(r"[a-z0-9_#.-]+", t[1])
        if len(s) != len(t):
            return False
        shape = r"([xwbhsdqv])(\d+)(\.\w+)?$"
        both = [(re.match(shape, x), re.match(shape, y)) for x, y in zip(s, t) if x != y]
        if not both or not all(x and y and x[1] == y[1] and x[3] == y[3] and int(y[2]) - int(x[2]) == b - a for x, y in both) or int(both[0][0][2]) != a:
            return False
        found = True
    return found


def more():
    """Words of the kinds that a program is likely to need, whether one has been seen or not. Those that do not exist are left out later."""
    b = lambda n, at: [i << at for i in range(1 << n)]
    def all_of(base, *parts):
        for p in itertools.product(*parts):
            w = base
            for x in p:
                w |= x
            yield w
    r = 1 | 2 << 5
    m = 3 << 16
    sf = [0, 1 << 31]
    # With a number, which the key leaves out
    yield from all_of(0x11000400 | r, sf, b(2, 29))
    yield from all_of(0x12000000 | r, sf, b(2, 29))
    yield from all_of(0x12800000 | 1, sf, [0, 2 << 29, 3 << 29], b(2, 21))
    yield from all_of(0x18000000 | 1, b(2, 30), b(1, 26))
    yield from (0x10000001, 0x90000001)
    # The system's
    yield from (at | 1 for at in (0xd50b7e20, 0xd50b7a20, 0xd50b7b20, 0xd50b7520, 0xd50b7420))
    yield from all_of(0xd503201f, b(7, 5))
    yield from all_of(0xd503301f, b(4, 8), b(3, 5))
    yield from (0xd500401f, 0xd500403f, 0xd500405f, 0x3a00080d | 2 << 5, 0x3a00480d | 2 << 5)
    yield from all_of(0xba000400 | 2 << 5, b(6, 15), b(4, 0))
    yield from (at | 1 for at in (0xd53b4200, 0xd51b4200, 0xd53b4400, 0xd51b4400, 0xd53b4420, 0xd51b4420, 0xd53bd040, 0xd53bd060, 0xd53be040, 0xd53b0020, 0xd53b00e0))
    for s in (0, 1):
        for at in (0x13000000, 0x33000000, 0x53000000):
            yield from all_of(at | s << 31 | s << 22 | r, b(5 + s, 16), b(5 + s, 10))
        yield from all_of(0x0a000000 | s << 31 | r | m, b(2, 29), b(2, 22), b(1, 21), b(5 + s, 10))
        yield from all_of(0x0b000000 | s << 31 | r | m, b(2, 29), [0, 1 << 22, 2 << 22], b(5 + s, 10))
        yield from all_of(0x13800000 | s << 31 | s << 22 | r | m, b(5 + s, 10))
    yield from all_of(0x0b200000 | r | m, sf, b(2, 29), b(3, 13), [i << 10 for i in range(5)])
    yield from all_of(0x1a800000 | r | m, sf, b(1, 30), b(4, 12), b(1, 10))
    yield from all_of(0x1a000000 | r | m, sf, b(2, 29))
    yield from all_of(0x1ac00000 | r | m, sf, b(6, 10))
    yield from all_of(0x5ac00000 | r, sf, b(6, 10))
    yield from all_of(0x1b000000 | r | m | 4 << 10, sf, b(3, 21), b(1, 15))
    yield from all_of(0x3a400000 | 2 << 5 | m, sf, b(1, 30), b(4, 12), b(4, 0))
    # Memory
    yield from all_of(0x38200800 | r | m, b(2, 30), b(1, 26), b(2, 22), b(3, 13), b(1, 12))
    yield from all_of(0x39000000 | r, b(2, 30), b(1, 26), b(2, 22), [0, 1 << 10])
    yield from all_of(0x38000000 | r, b(2, 30), b(1, 26), b(2, 22), [0, 1 << 12])
    yield from all_of(0x29000000 | r | 4 << 10, b(2, 30), b(1, 26), b(1, 22), [0, 1 << 15])  # those that move the base: Plan in pieces.cpp
    yield from all_of(0x19000000 | r, b(2, 30), b(2, 22), [0, 1 << 12])
    yield from all_of(0x38200000 | r | m, b(2, 30), b(2, 22), b(4, 12))
    yield from all_of(0x08207c00 | r | m, b(2, 30), b(1, 23), b(1, 22), b(1, 15))
    yield from all_of(0x081f7c00 | r, b(2, 30), b(1, 23), b(1, 22), b(1, 15))
    yield from all_of(0x08007c00 | r | m, b(2, 30), b(1, 15))
    yield from all_of(0x38bfc000 | r, b(2, 30))
    yield from all_of(0x08207c00 | 2 | 2 << 5 | 4 << 16, b(1, 30), b(1, 22), b(1, 15))
    yield from all_of(0x887f0000 | r | 4 << 10, b(1, 30), b(1, 15))
    yield from all_of(0x88200000 | r | 4 << 10 | m, b(1, 30), b(1, 15))
    yield from all_of(0x0c000000 | r, b(1, 30), b(1, 22), b(4, 12), b(2, 10), [0, 0x9f0000])
    yield from all_of(0x0d000000 | r, b(1, 30), b(2, 21), b(3, 13), b(1, 12), b(2, 10), [0, 0x9f0000])
    yield from all_of(0x9b407c00 | r | m, b(1, 23))
    # Vectors
    yield from all_of(0x0f000400 | 1, b(1, 30), b(1, 29), b(3, 16), b(4, 12), b(5, 5))
    yield from all_of(0x1e201000 | 1, b(2, 22), b(8, 13))
    yield from all_of(0x0f000400 | r, b(1, 30), b(1, 29), b(1, 28), b(7, 16), b(5, 11))
    yield from all_of(0x0e000400 | r, b(1, 30), b(1, 29), b(1, 28), b(5, 16), b(4, 11))
    yield from all_of(0x0e200400 | r | m, b(1, 30), b(1, 29), b(1, 28), b(2, 22), b(5, 11))
    yield from all_of(0x0e000400 | r | m, b(1, 30), b(1, 29), b(1, 28), b(2, 22), b(5, 11))
    yield from all_of(0x0e200800 | r, b(1, 30), b(1, 29), b(1, 28), b(2, 22), b(5, 12))
    yield from all_of(0x0e300800 | r, b(1, 30), b(1, 29), b(1, 28), b(2, 22), b(5, 12))
    yield from all_of(0x0e780800 | r, b(1, 30), b(1, 29), b(1, 28), b(1, 23), b(5, 12))
    yield from all_of(0x0e200000 | r | m, b(1, 30), b(1, 29), b(1, 28), b(2, 22), b(4, 12))
    yield from all_of(0x0e000800 | r | m, b(1, 30), b(2, 22), b(3, 12))
    yield from all_of(0x0e000000 | r | m, b(1, 30), b(2, 13), b(1, 12))
    yield from all_of(0x2e000000 | r | m, b(1, 30), b(4, 11))
    yield from all_of(0x0f000000 | r | m, b(1, 30), b(1, 29), b(1, 28), b(2, 22), b(1, 21), b(4, 12), b(1, 11))
    yield from all_of(0x4e284800 | r, b(2, 12))
    yield from all_of(0x5e000000 | r | m, b(3, 12))
    yield from all_of(0x5e280800 | r, b(2, 12))
    # Single floating point numbers
    yield from all_of(0x1e204000 | r, b(2, 22), b(6, 15))
    yield from all_of(0x1e200800 | r | m, b(2, 22), b(4, 12))
    yield from all_of(0x1e202000 | 2 << 5 | m, b(2, 22), b(2, 3))
    yield from all_of(0x1e200c00 | r | m, b(2, 22), b(4, 12))
    yield from all_of(0x1e200000 | r, sf, b(2, 22), b(2, 19), b(3, 16))
    yield from all_of(0x1f000000 | r | m | 4 << 10, b(2, 22), b(1, 21), b(1, 15))


def kinds(keys, key):
    """{(the key with our registers, which fields hold one): the fields that mean the stack pointer when 31}"""
    known, shapes = {}, {}
    for k in itertools.chain(keys, map(key, more())):
        if k & 0x1c000000 == 0x14000000 and k >> 24 != 0xd5 or not k:  # no jumps, but what is about the system
            continue
        # The answer depends on more than the opcode, but not on which registers there are.
        rough = None
        for mask in range(15, -1, -1):
            if mask & 4 and by_constant(k):
                continue
            w = k
            for f in range(4):
                if mask >> f & 1:
                    w = put(w, f, OURS[f])
            if (w, mask) in known:
                rough = mask
                break
        if rough is not None:
            continue
        if not text(k):
            continue
        mask = sum(1 << f for f in range(4) if is_register(k, f))
        w = k
        for f in range(4):
            if mask >> f & 1:
                w = put(w, f, OURS[f])
        if not text(w):
            continue
        sp = 0
        for f in range(4):
            if mask >> f & 1:
                t = text(put(w, f, 31))
                if t and re.search(r"\bw?sp\b", t[1]):
                    sp |= 1 << f
        fields = {f: registers(w, f) for f in range(4) if mask >> f & 1}
        if None not in fields.values():
            known[w, mask] = 1 | sp << 1 | sum(n << 5 + 3 * f for f, n in fields.items())
    return known


def registers(w, field):
    """1 for vector registers, and twice how many more than one there are"""
    # is_register can succeed for low registers even if this group cannot start at x24.
    probes = [text(put(w, field, r)) for r in (24, 26)]
    if None in probes:
        return None
    s, t = (re.findall(r"[a-z0-9_#.-]+", operands) for _, operands in probes)
    both = [x for x, y in zip(s, t) if x != y]
    if not both:
        return None
    return (both[0][0] not in "xw") | len(both) - 1 << 1


def used(info, mask):
    """Which of XS and VS a kind has, as bits"""
    u = 0
    for f in range(4):
        if mask >> f & 1:
            n = info >> 5 + 3 * f
            u |= (2 << (n >> 1 & 3)) - 1 << ((7 + 4 * f) if n & 1 else 2 * f)
    return u


def steps(ip, t, combinations, ios, slots={}):
    """The pieces around the one for a kind, in the order that pieces.cpp counts on: None where there is none."""
    x, v = lambda i: "[sp, #%d]" % (8 * i), lambda i: "[sp, #%d]" % (64 + 16 * i)
    own = lambda r: r in (ip, t) or ios and r == 18
    thread = lambda d: [" mrs x%d, tpidrro_el0" % d, " and x%d, x%d, #0xfffffffffffffff8" % (d, d)]
    wide = ip != 29  # A 64-bit program may have its stack 8 bytes off, which no access through sp allows. So what sp was is kept, and an even one used.
    below = 512 if slots else 16  # Mac code has something of its own in the first 128 bytes there
    if wide:
        yield [" ldr x%d, [x%d, #8]" % (ip, ip), " mov x%d, sp" % t, " stp x%d, x%d, [x%d, #-%d]" % (t, t, t, below), " sub x%d, x%d, #%d" % (t, t, FRAME), " and x%d, x%d, #~15" % (t, t),
               " mov sp, x%d" % t, " ldr x%d, [sp, #%d]" % (t, FRAME + 8 - below), " str x%d, %s" % (t, x(7)), " ldr x%d, [x%d]" % (t, ip), " br x%d" % t]
    else:
        yield [" ldr x%d, [x%d, #8]" % (ip, ip), " sub sp, sp, #%d" % FRAME, " ldr x%d, [x%d]" % (t, ip), " br x%d" % t]
    yield [" ldr x%d, [x%d, #8]" % (t, ip), " add x12, x12, x%d" % t]
    for i, s in enumerate(XS):
        yield [" str x%d, %s" % (s, x(i)), " ldr x%d, [x%d, #8]" % (s, ip)]
    for i, s in enumerate(XS):
        for r in range(33):
            yield [" str x%d, %s" % (s, x(i))] + thread(s) + [" ldr x%d, [x%d, #%d]" % (s, s, slots[r])] if r in slots else None if own(r) else [" str x%d, %s" % (s, x(i)), (" ldr x%d, %s" % (s, x(7)) if wide else " add x%d, sp, #%d" % (s, FRAME)) if r == 32 else " mov x%d, %s" % (s, "xzr" if r == 31 else "x%d" % r)]
    for i, s in enumerate(XS):
        for j in range(7):
            yield [" str x%d, %s" % (s, x(i)), " ldr x%d, %s" % (s, x(j))]
    for s in XS:
        for r in range(31):
            yield thread(t) + [" str x%d, [x%d, #%d]" % (s, t, slots[r])] if r in slots else None if own(r) else [" mov x%d, x%d" % (r, s)]
    for s in XS:
        for j in range(7):
            yield [" str x%d, %s" % (s, x(j))]
    for s in XS:
        yield [" str x%d, %s" % (s, x(7))]
    for i, s in enumerate(VS):
        for r in range(32):
            yield [" str q%d, %s" % (s, v(i)), " mov v%d.16b, v%d.16b" % (s, r)]
    for i, s in enumerate(VS):
        for j in range(13):
            yield [" str q%d, %s" % (s, v(i)), " ldr q%d, %s" % (s, v(j))]
    for s in VS:
        for r in range(32):
            yield [" mov v%d.16b, v%d.16b" % (r, s)]
    for s in VS:
        for j in range(13):
            yield [" str q%d, %s" % (s, v(j))]
    for u in combinations:
        back = [" ldr x%d, %s" % (s, x(i)) for i, s in enumerate(XS) if u >> i & 1] + [" ldr q%d, %s" % (s, v(i)) for i, s in enumerate(VS) if u >> 7 + i & 1]
        go = [" ldr x%d, [x%d, #8]" % (ip, ip), " ldr x%d, [x%d]" % (t, ip), " br x%d" % t]
        yield back + ([" ldr x%d, %s" % (t, x(7)), " mov sp, x%d" % t] if wide else [" add sp, sp, #%d" % FRAME]) + go
        yield back + [" ldr x%d, %s" % (t, x(7)), " mov sp, x%d" % t] + go


# The registers that hold the program's own ones, which it may use in any combination: general and vector. As in FEX's Arm64Emitter.cpp.
GUEST = {32: (tuple(range(4, 12)), tuple(range(16, 24)))}


def relatives(keys, known, bits):
    """The keys with every other register of the program in the place of each. FEX's own registers stay."""
    out = set()
    if bits not in GUEST:
        return out
    done = set()
    for k in keys:
        if k & 0x1c000000 == 0x14000000:  # jumps and the system
            continue
        for mask in range(15, -1, -1):
            w = k
            for f in range(4):
                if mask >> f & 1:
                    w = put(w, f, OURS[f])
            if (w, mask) in known:
                break
        else:
            continue
        info, free = known[w, mask], []
        for f in range(4):
            if mask >> f & 1 and k >> FIELDS[f] & 31 in GUEST[bits][info >> 5 + 3 * f & 1]:
                if info >> 6 + 3 * f & 3:
                    break  # several registers in a row
                free.append((f, GUEST[bits][info >> 5 + 3 * f & 1]))
        else:
            base = k
            for f, _ in free:
                base = put(base, f, 0)
            if not free or (base, tuple(free)) in done:
                continue
            done.add((base, tuple(free)))
            for regs in itertools.product(*(r for _, r in free)):
                x = base
                for (f, _), r in zip(free, regs):
                    x = put(x, f, r)
                out.add(x)
    return out
