"""Check the generated map with keys that differ only above the table mask."""
from gen import hashed

rows = [(0x36000000 | r | (n << 19), 0, n, 1 + r * 32 + n) for r in range(16) for n in range(32)]
t = hashed(rows)
mask = len(t) // 4 - 1
probes = []
for a, b, offset, ident in rows:
    h = ((a << 32 | b) * 0x9e3779b97f4a7c15 >> 32) & 0xffffffff
    i = (h ^ (h >> 16)) & mask
    for k in range(1, mask + 2):
        assert t[4*i+3]
        if t[4*i:4*i+2] == [a, b]:
            assert t[4*i+2:4*i+4] == [offset, ident]
            probes.append(k)
            break
        i = (i + 1) & mask
assert len(probes) == len(rows) and max(probes) < 16
print(len(probes), max(probes))

# Sequence IDs must keep their previous layout.
pairs = [(i, i * 7, i, i) for i in range(1, 65)]
indices = hashed(pairs, fold=False)
for a, b, offset, ident in pairs:
    slot = (((a << 32 | b) * 0x9e3779b97f4a7c15) >> 32) & (len(indices) // 4 - 1)
    while indices[4*slot+3] and indices[4*slot:4*slot+2] != [a, b]:
        slot = (slot + 1) & (len(indices) // 4 - 1)
    assert indices[4*slot+3] == ident
