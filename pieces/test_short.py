"""Small recordings and the first lengths that can pass the reuse threshold."""
import numpy as np

from gen import LONGEST, often


def sequences(words):
    run = np.array(words, dtype='u4')
    return often(run, np.zeros(len(run), dtype=bool), [7], 10)


for size in range(LONGEST + 1):
    # A sequence needs three occurrences, including overlapping ones.
    assert sorted(sequences([1] * size)) == [(7,) * n for n in range(2, size - 1)]
    assert sequences([1, 0] * size) == []
