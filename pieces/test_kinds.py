"""Run with python3 pieces/test_kinds.py and Capstone 5.0.6."""
from unittest.mock import patch

import kinds

# ST64BV accepts a group starting at x8. A probe starting at x24 fails.
restricted = 0xf824b188
regular = 0x8b040188  # add x8, x12, x4
assert kinds.text(restricted)[0] == "st64bv"
assert kinds.is_register(restricted, 0)
assert not kinds.text(kinds.put(restricted, 0, 24))

with patch.object(kinds, "more", return_value=()):
    expected = kinds.kinds([regular], lambda k: k)
    assert (regular, 7) in expected
    assert kinds.kinds([restricted, regular], lambda k: k) == expected
