import hashlib, plistlib, struct, sys

PAGE = 4096


def der(value):
    if isinstance(value, bool):
        return b"\x01\x01" + (b"\xff" if value else b"\x00")
    if isinstance(value, str):
        return wrap(0x0C, value.encode())
    if isinstance(value, dict):
        return wrap(0xB0, b"".join(wrap(0x30, der(k) + der(value[k])) for k in sorted(value)))
    raise SystemExit("sign.py: unsupported entitlement value")


def wrap(tag, body):
    n = len(body)
    size = bytes([n]) if n < 128 else (lambda b: bytes([0x80 | len(b)]) + b)(n.to_bytes((n.bit_length() + 7) // 8, "big"))
    return bytes([tag]) + size + body


def blob(magic, body):
    return struct.pack(">II", magic, len(body) + 8) + body


def signature(code, name, text_size, xml):
    entitlements = blob(0xFADE7171, xml)
    encoded = blob(0xFADE7172, wrap(0x70, b"\x02\x01\x01" + der(plistlib.loads(xml))))
    requirements = blob(0xFADE0C01, struct.pack(">I", 0))
    special = {2: requirements, 5: entitlements, 7: encoded}
    hashes = b"".join(hashlib.sha256(special[i]).digest() if i in special else bytes(32) for i in range(7, 0, -1))
    pages = [code[i:i + PAGE] for i in range(0, len(code), PAGE)]
    ident = name.encode() + b"\0"
    head = 88
    offset = head + len(ident) + len(hashes)
    fields = struct.pack(">IIIIIIIBBBBI", 0x20400, 2, offset, head, 7, len(pages), len(code), 32, 2, 0, 12, 0)
    fields += struct.pack(">IIIQQQQ", 0, 0, 0, 0, 0, text_size, 1)
    directory = blob(0xFADE0C02, fields + ident + hashes + b"".join(hashlib.sha256(p).digest() for p in pages))
    parts = [(0, directory), (2, requirements), (5, entitlements), (7, encoded)]
    at = 12 + 8 * len(parts)
    index = b""
    for slot, part in parts:
        index += struct.pack(">II", slot, at)
        at += len(part)
    return blob(0xFADE0CC0, struct.pack(">I", len(parts)) + index + b"".join(p for _, p in parts))


def sign(path, name, xml):
    data = bytearray(open(path, "rb").read())
    magic, _, _, _, count = struct.unpack_from("<5I", data)
    if magic != 0xFEEDFACF:
        raise SystemExit("sign.py: not a 64-bit Mach-O file")
    at, linkedit, place, text_size = 32, None, None, 0
    for _ in range(count):
        kind, size = struct.unpack_from("<II", data, at)
        if kind == 0x19:
            segment = data[at + 8:at + 24].rstrip(b"\0")
            if segment == b"__LINKEDIT":
                linkedit = at
            if segment == b"__TEXT":
                text_size = struct.unpack_from("<Q", data, at + 48)[0]
        if kind == 0x1D:
            place = at
        at += size
    if linkedit is None or place is None:
        raise SystemExit("sign.py: link with -adhoc_codesign first")
    start = struct.unpack_from("<I", data, place + 8)[0]
    size = len(signature(bytes(start), name, text_size, xml))
    begin = struct.unpack_from("<Q", data, linkedit + 40)[0]
    length = start + size - begin
    struct.pack_into("<I", data, place + 12, size)
    struct.pack_into("<Q", data, linkedit + 32, (length + 0x3FFF) & ~0x3FFF)
    struct.pack_into("<Q", data, linkedit + 48, length)
    code = bytes(data[:start])
    with open(path, "wb") as f:
        f.write(code + signature(code, name, text_size, xml))


if __name__ == "__main__":
    sign(sys.argv[1], sys.argv[2], open(sys.argv[3], "rb").read())
