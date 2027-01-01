import hashlib, pathlib, plistlib, struct, sys, tempfile

app = pathlib.Path(__file__).resolve().parent.parent / "app"
sys.path.insert(0, str(app))
import sign

xml = (app / "PocketDeck.entitlements").read_bytes()


def check(path):
    data = path.read_bytes()
    at, count = 32, struct.unpack_from("<I", data, 16)[0]
    for _ in range(count):
        kind, size = struct.unpack_from("<II", data, at)
        if kind == 0x1D:
            start, length = struct.unpack_from("<II", data, at + 8)
        if kind == 0x19 and data[at + 8:at + 24].rstrip(b"\0") == b"__LINKEDIT":
            begin, extent = struct.unpack_from("<QQ", data, at + 40)
        at += size
    assert start + length == len(data) == begin + extent
    magic, total, parts = struct.unpack_from(">III", data, start)
    assert (magic, total, parts) == (0xFADE0CC0, length, 4)
    blobs = {}
    for i in range(parts):
        slot, offset = struct.unpack_from(">II", data, start + 12 + 8 * i)
        size = struct.unpack_from(">I", data, start + offset + 4)[0]
        blobs[slot] = data[start + offset:start + offset + size]
    assert plistlib.loads(blobs[5][8:]) == plistlib.loads(xml)
    directory = blobs[0]
    hashes, name, special, pages, limit = struct.unpack_from(">5I", directory, 16)
    assert limit == start and directory[name:directory.index(b"\0", name)] == b"PocketDeck"
    assert pages == -(-start // 4096)
    for i in range(pages):
        page = data[i * 4096:min((i + 1) * 4096, start)]
        assert directory[hashes + 32 * i:hashes + 32 * i + 32] == hashlib.sha256(page).digest()
    for slot in range(1, special + 1):
        want = hashlib.sha256(blobs[slot]).digest() if slot in blobs else bytes(32)
        assert directory[hashes - 32 * slot:hashes - 32 * slot + 32] == want
    assert blobs[7][8:].startswith(b"\x70") and b"increased-memory-limit\x01\x01\xff" in blobs[7]


if len(sys.argv) > 1:
    check(pathlib.Path(sys.argv[1]))
else:
    with tempfile.TemporaryDirectory() as folder:
        path = pathlib.Path(folder) / "app"
        segment = lambda name, offset, size: struct.pack("<II16s4Q4I", 0x19, 72, name, offset, 0x4000, offset, size, 1, 1, 0, 0)
        commands = segment(b"__TEXT", 0, 0x4000) + segment(b"__LINKEDIT", 0x4000, 0x1010) + struct.pack("<4I", 0x1D, 16, 0x5000, 0x10)
        header = struct.pack("<8I", 0xFEEDFACF, 0x100000C, 0, 2, 3, len(commands), 0, 0)
        path.write_bytes((header + commands).ljust(0x5010, b"\1"))
        for _ in range(2):
            sign.sign(path, "PocketDeck", xml)
            check(path)
print("Signature and entitlements match")
