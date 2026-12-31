"""Makes Windows files for ARM64 run from signed pages: signed.py [--marks] <to> <file or folder or @list of them>...

iOS runs only pages of signed files, unchanged. So everything that Wine otherwise changes in the code while it loads a file is done here:
- iOS does not keep x18, where Windows code has its thread block. Each use of it goes through a small piece of code behind the section that reads the block
  from a thread slot with a fixed number (KEY, which Wine takes, see patch.py).
- The code may not hold addresses, which depend on where the file lies.
The changed files go to <to>, and the code of all of them to <to>/code.dylib, which is to be signed. A file says in the unused part of its DOS header where
its code is in there, and Wine maps it from there to where it would lie anyway. So any number of processes run the same code, each with data of its own.
With --marks the files are not written. <to>/marks.json has what is to change in the header of each: its size, its SHA-256, and places with their new
bytes. All else that is different is code, which nothing reads from the file. The app puts the marks in on the phone (app/SignedProton.h).
"""
import hashlib
import json
import multiprocessing
import pathlib
import re
import struct
import sys

import capstone

KEY = 511
PAGE = 0x4000
MAGIC = b"DDsc"
ROOM = struct.pack("<I", 0xD4201B80)  # a breakpoint that nothing runs into; at the end of the code it stands for free room, see WebCpu.inc
A64 = capstone.Cs(capstone.CS_ARCH_ARM64, capstone.CS_MODE_ARM)
A64.detail = True


def text(word):
    i = next(A64.disasm(struct.pack("<I", word), 0), None)
    return f"{i.mnemonic} {i.op_str}" if i else None


def words(s):
    return s.replace("[", " ").replace("]", " ").replace(",", " ").replace("!", " ").split()


def swapped(word, to):
    """The instruction with x<to> in the place of x18"""
    want = re.sub("(?<![0-9a-z])([xw])18(?![0-9a-z])", lambda m: m[1] + str(to), text(word))
    fields = [s for s in (0, 5, 10, 16) if word >> s & 31 == 18]
    for some in range(1, 1 << len(fields)):
        new = word
        for i, s in enumerate(fields):
            if some >> i & 1:
                new = new & ~(31 << s) | to << s
        if text(new) == want:
            return new
    raise SystemExit(f"cannot change {text(word)}")


def below(word, by):
    """The same instruction when the stack pointer is <by> lower"""
    ops = words(text(word))
    if "sp" not in ops:
        return word
    if word >> 24 & 0x3B == 0x39 and word >> 5 & 31 == 31:  # load or store with an unsigned offset
        scale = word >> 30
        new = word + (by >> scale << 10)
    elif word >> 25 & 0x1F == 0x14 and word >> 23 & 3 == 2 and word >> 31:  # pair with an offset
        new = word & ~(0x7F << 15) | ((word >> 15) + by // 8 & 0x7F) << 15
    else:
        raise SystemExit(f"cannot move {text(word)}")
    a, b = text(word), text(new)
    old = int(words(a)[-1][1:], 0) if "#" in a else 0
    if int(words(b)[-1][1:], 0) != old + by:
        raise SystemExit(f"{a} became {b}")
    return new


def teb(reg):
    return [0xD53BD060 | reg, 0x927DF000 | reg << 5 | reg, 0xF9400000 | KEY << 10 | reg << 5 | reg]  # mrs, and #~7, ldr


def jump(at, to):
    d = to - at
    assert not d & 3 and abs(d) < 1 << 27
    return 0x14000000 | d >> 2 & 0x3FFFFFF


def instead(word):
    """What runs in the place of an instruction that reads x18"""
    i = next(A64.disasm(struct.pack("<I", word), 0))
    ops = words(i.op_str)
    used = {int(o[1:]) for o in ops if o[0] in "xw" and o[1:].isdigit()}
    read, written = ({i.reg_name(r) for r in s} for s in i.regs_access())
    first = ops[0]
    if first[0] in "xw" and first[1:].isdigit() and first in written and not {f"x{first[1:]}", f"w{first[1:]}"} & read and int(first[1:]) != 18 and not i.writeback:
        own = int(first[1:])  # it is overwritten anyway
        return [*teb(own), swapped(word, own)]
    free = next(r for r in (16, 17, 15, 14, 13, 12) if r not in used)
    return [0xF81F0FE0 | free, *teb(free), below(swapped(word, free), 16), 0xF84107E0 | free]  # str x, [sp, #-16]!; ...; ldr x, [sp], #16


def other_code(d, opt, sections, rva):
    """The x64 parts of the code of a file that is for both kinds of programs, as offsets in the section"""
    base = struct.unpack_from("<Q", d, opt + 24)[0]

    def at(rva):
        s = next(s for s in sections if s[2] <= rva < s[2] + max(s[1], s[3]))
        return s[4] + rva - s[2]
    config, length = struct.unpack_from("<II", d, opt + 112 + 10 * 8)
    if not length or struct.unpack_from("<I", d, at(config))[0] < 0xD0:
        return []
    more = struct.unpack_from("<Q", d, at(config) + 0xC8)[0]
    if not more:
        return []
    ranges, count = struct.unpack_from("<II", d, at(more - base) + 4)
    parts = struct.iter_unpack("<II", d[at(ranges) : at(ranges) + 8 * count])
    return [((a & ~3) - rva, (a & ~3) - rva + n) for a, n in parts if a & 3 == 2]


def for_x64(d, out, opt, sections):
    """Makes the header of a file for both kinds of programs that which x64 ones get, as Wine does when it loads the file (update_arm64x_mapping)"""
    def at(rva):
        s = next(s for s in sections if s[2] <= rva < s[2] + max(s[1], s[3]))
        return s[4] + rva - s[2]
    config, length = struct.unpack_from("<II", d, opt + 112 + 10 * 8)
    if not length or struct.unpack_from("<I", d, at(config))[0] < 0xE6:
        return
    offset, number = struct.unpack_from("<IH", d, at(config) + 0xE0)
    if not number:
        return
    p = sections[number - 1][4] + offset
    version, size = struct.unpack_from("<II", d, p)
    if version != 1:
        raise SystemExit(f"dynamic relocations of version {version}")
    p, end = p + 8, p + 8 + size
    while p < end:
        symbol, size = struct.unpack_from("<QI", d, p)
        p, stop = p + 12, p + 12 + size
        while symbol == 6 and p + 8 < stop:
            page, n = struct.unpack_from("<II", d, p)
            if not n:
                break
            q, last, p = p + 8, p + n, p + n
            while q < last and (e := struct.unpack_from("<H", d, q)[0]):
                to, kind, arg = page + (e & 0xFFF), e >> 12 & 3, e >> 14
                q += 2
                value = bytes(1 << arg)
                if kind == 1:
                    value = d[q : q + (1 << arg)]
                    q += max(1 << arg, 2)
                elif kind == 2:
                    by = struct.unpack_from("<H", d, q)[0] * (8 if arg & 2 else 4)
                    q += 2
                    if to < len(out):
                        value = struct.pack("<I", struct.unpack_from("<I", out, to)[0] + (-by if arg & 1 else by) & 0xFFFFFFFF)
                if to < len(out):
                    out[to : to + len(value)] = value
        p = stop


def convert(data, name):
    """The changed file, but for where its code is, and the code"""
    d = bytearray(data)
    nt = struct.unpack_from("<I", d, 0x3C)[0]
    machine, count = struct.unpack_from("<HH", d, nt + 4)
    opt, table = nt + 24, nt + 24 + struct.unpack_from("<H", d, nt + 20)[0]
    if machine not in (0xAA64, 0x8664):  # the second for 64-bit programs
        raise SystemExit(f"{name}: not for ARM64")
    align, size = struct.unpack_from("<I", d, opt + 32)[0], struct.unpack_from("<I", d, opt + 56)[0]
    file_align = struct.unpack_from("<I", d, opt + 36)[0]
    sections = [list(struct.unpack_from("<8sIIII", d, table + 40 * i)) + [struct.unpack_from("<I", d, table + 40 * i + 36)[0], i] for i in range(count)]
    code = [s for s in sections if s[5] & 0x20000000 and s[0].rstrip(b"\0") != b".hexpthk"]  # that one is for x64 programs
    if not code and align % PAGE == 0:
        return d, b"", 0
    # With sections closer together than iOS's pages, the header may share one with the code, but nothing else may
    front = len(code) == 1 and align % PAGE != 0 and code[0][2] < PAGE and code[0][2] == min(s[2] for s in sections) and machine == 0xAA64
    if len(code) != 1 or align % PAGE and not front:
        raise SystemExit(f"{name}: {len(code)} sections with code, aligned to {align:#x}")
    _, vsize, rva, _, _, _, index = code[0]
    last = next((s for s in sections if s[0].rstrip(b"\0") == b".hexpthk" and s[2] > rva), code[0])  # what is added goes behind this one
    end = min([s[2] for s in sections if s[2] > last[2]] + [(size + PAGE - 1) & ~(PAGE - 1)])
    if any(rva < s[2] < last[2] for s in sections):
        raise SystemExit(f"{name}: a section between those with code")
    if front and end % PAGE:
        raise SystemExit(f"{name}: data in the last page of the code")
    body = bytearray(end - rva)
    for s in {code[0][6]: code[0], last[6]: last}.values():
        part = d[s[4] : s[4] + min(s[1], s[3])]
        body[s[2] - rva : s[2] - rva + len(part)] = part

    reloc, length = struct.unpack_from("<II", d, opt + 112 + 5 * 8)
    if length:
        holder = next(s for s in sections if s[2] <= reloc < s[2] + max(s[1], s[3]))
        at = holder[4] + reloc - holder[2]
        stop = at + length
        while at < stop:
            page, n = struct.unpack_from("<II", d, at)
            for (e,) in struct.iter_unpack("<H", d[at + 8 : at + n]):
                if e >> 12 and rva <= page + (e & 0xFFF) < end:
                    raise SystemExit(f"{name}: the code holds an address at {page + (e & 0xFFF):#x}")
            at += n

    foreign = other_code(d, opt, sections, rva)
    n = vsize // 4
    code_words = list(struct.unpack_from(f"<{n}I", body))
    literal = {i for a, b in foreign for i in range(a // 4, (b + 3) // 4)}
    for i, w in enumerate(code_words):
        if i in literal:
            continue
        if w >> 24 in (0x18, 0x1C, 0x98, 0x58, 0x5C, 0x9C):
            to = i + ((w >> 5 & 0x7FFFF) ^ 0x40000) - 0x40000
            literal.update(range(to, to + {0x58: 2, 0x5C: 2, 0x9C: 4}.get(w >> 24, 1)))
    free = last[2] - rva + last[1]
    while free >= 4 and body[free - 4 : free] == ROOM:
        free -= 4
    free = (free + 15) & ~15
    for i, w in enumerate(code_words):
        if i in literal:
            continue
        if w & 0xFFFFFFE0 == 0xD53BD060 and i + 2 < n:  # code that reads the slot by itself has any number in it
            r = w & 31
            if code_words[i + 1] == 0x927DF000 | r << 5 | r and code_words[i + 2] & 0xFFC003FF == 0xF9400000 | r << 5 | r:
                struct.pack_into("<I", body, 4 * i + 8, 0xF9400000 | KEY << 10 | r << 5 | r)
            continue
        if 18 not in (w & 31, w >> 5 & 31, w >> 10 & 31, w >> 16 & 31):
            continue
        t = text(w)
        if not t or not {"x18", "w18"} & set(words(t)):
            continue
        ins = next(A64.disasm(struct.pack("<I", w), 0))
        if not {"x18", "w18"} & {ins.reg_name(r) for r in ins.regs_access()[0]}:
            continue  # only written, and never read again
        new = instead(w)
        if free + 4 * len(new) + 4 > len(body):
            raise SystemExit(f"{name}: no room behind the code")
        struct.pack_into("<I", body, 4 * i, jump(4 * i, free))
        struct.pack_into(f"<{len(new) + 1}I", body, free, *new, jump(free + 4 * len(new), 4 * i + 4))
        free += 4 * len(new) + 4

    out = bytearray(d[: min(s[4] for s in sections if s[3])])
    for s in sections:
        content = d[s[4] : s[4] + s[3]]
        if s[6] == index:
            content = body[: s[3]]
        if s[6] == last[6]:
            content = body[s[2] - rva : (free + file_align - 1) & ~(file_align - 1)]
            struct.pack_into("<I", out, table + 40 * s[6] + 8, free - (s[2] - rva))
        if s[3]:
            struct.pack_into("<II", out, table + 40 * s[6] + 16, len(content), len(out))
        out += content if s[3] else b""
    if front:
        head = bytearray(out[: min(rva, len(out))])
        for_x64(d, head, opt, sections)
        struct.pack_into("<II", head, opt + 112 + 5 * 8, 0, 0)  # Wine has relocated the file when it maps this, but the address in here stays the old one
        return out, head + bytes(rva - len(head)) + body, 0
    return out, body[: (free + PAGE - 1) & ~(PAGE - 1)], rva


def library(parts):
    """A Mach-O library that is nothing but the code"""
    def command(kind, body):
        return struct.pack("<II", kind, 8 + len(body)) + body
    def segment(name, at, size, file_at, file_size, prot, sections=b"", n=0):
        return command(0x19, struct.pack("<16sQQQQiiII", name, at, size, file_at, file_size, prot, prot, n, 0) + sections)
    size = len(parts)
    def library_name(kind, name):
        name += bytes(8 - len(name) % 8)
        return command(kind, struct.pack("<IIII", 24, 2, 0x10000, 0x10000) + name)
    section = struct.pack("<16s16sQQIIIIIIII", b"__text", b"__TEXT", PAGE, size - PAGE, PAGE, 14, 0, 0, 0x80000400, 0, 0, 0)
    commands = [
        segment(b"__TEXT", 0, size, 0, size, 5, section, 1),
        segment(b"__LINKEDIT", size, PAGE, size, 8, 1),
        library_name(0xD, b"@rpath/code.dylib"),
        library_name(0xC, b"/usr/lib/libSystem.B.dylib"),  # dyld takes none without it
        command(0x2, struct.pack("<IIII", size, 0, size, 8)),
        command(0xB, struct.pack("<18I", *[0] * 18)),
        command(0x1B, hashlib.sha256(parts).digest()[:16]),
        command(0x32, struct.pack("<IIII", 2, 0x110000, 0x1A0000, 0)),
        command(0x2C, struct.pack("<IIII", PAGE, size - PAGE, 0, 0)),  # what the App Store encrypts
    ]
    header = struct.pack("<8I", 0xFEEDFACF, 0x100000C, 0, 6, len(commands), sum(map(len, commands)), 0x100085, 0) + b"".join(commands)
    parts[: len(header)] = header
    return bytes(parts) + bytes(8)


def marks(name, a, b):
    nt = struct.unpack_from("<I", a, 0x3C)[0]
    count, table = struct.unpack_from("<H", a, nt + 6)[0], nt + 24 + struct.unpack_from("<H", a, nt + 20)[0]
    patches = [[0x28, bytes(b[0x28:0x3C]).hex()]]
    head = bytearray(b[: table + 40 * count])
    head[0x28:0x3C] = a[0x28:0x3C]
    for i in range(count):
        at = table + 40 * i
        if head[at + 8 : at + 12] != a[at + 8 : at + 12]:  # how far the code reaches
            patches.append([at + 8, bytes(head[at + 8 : at + 12]).hex()])
        head[at + 8 : at + 12] = a[at + 8 : at + 12]
        head[at + 16 : at + 24] = a[at + 16 : at + 24]  # its place in the changed file
    if head != a[: len(head)]:
        raise SystemExit(f"{name}: something else in the header is different")
    return [len(a), hashlib.sha256(a).hexdigest(), patches]


def prepared(path):
    try:
        return path, convert(path.read_bytes(), path.name), None
    except SystemExit as why:
        return path, None, str(why)


if __name__ == "__main__":
    only = sys.argv[1] == "--marks"
    if only:
        del sys.argv[1]
    to = pathlib.Path(sys.argv[1])
    to.mkdir(parents=True, exist_ok=True)
    given = [n for a in sys.argv[2:] for n in (pathlib.Path(a[1:]).read_text().splitlines() if a[0] == "@" else [a])]
    paths = [f for a in map(pathlib.Path, given) for f in (sorted(a.iterdir()) if a.is_dir() else [a])]
    parts, files, left = bytearray(PAGE), [], []
    with multiprocessing.Pool(min(12, len(paths))) as pool:
        for path, done, why in pool.imap(prepared, paths):
            if why:
                left.append(why)
                continue
            out, body, rva = done
            if not body:  # it has no code
                if not only:
                    (to / path.name).write_bytes(out)
                continue
            files.append((path, out, len(parts), rva, len(body)))
            parts += body
    mark = hashlib.sha256(parts[PAGE:]).digest()[:4]  # the same in the library and in each file made with it
    code = bytearray(library(parts))
    code[PAGE - 4 : PAGE] = mark
    for name, out, at, rva, size in files:
        if not rva:  # the header is in there too
            struct.pack_into("<4sIII4s", code, at + 0x28, MAGIC, at, rva, size, mark)
    (to / "code.dylib").write_bytes(code)
    changes = {}
    for path, out, at, rva, size in files:
        struct.pack_into("<4sIII4s", out, 0x28, MAGIC, at, rva, size, mark)
        if only:
            changes[path.name] = marks(path.name, path.read_bytes(), out)
        else:
            (to / path.name).write_bytes(out)
    if only:
        (to / "marks.json").write_text(json.dumps(changes, separators=(",", ":")))
    print("\n".join(left))
    print(f"code.dylib: {len(files)} files, {len(code) >> 10} KB; {len(left)} left out")
