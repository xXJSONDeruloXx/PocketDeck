# SPDX-License-Identifier: GPL-3.0-only
# python3 fexwasm/test/aliases.py TEMP_DIR
# Compile aliases.mm + runtime.cpp with -I TEMP_DIR -fobjc-arc -fblocks -framework Metal -framework Foundation -std=c++20 for iOS Simulator.
from pathlib import Path
import sys
v=(Path(__file__).resolve().parents[1]/'wine/host.mm').read_text()
(Path(sys.argv[1])/'aliases.inc').write_text(v[v.index('struct Buffer {'):v.index('static std::vector<Process *> over;')]+v[v.index('extern "C" void fexwasm_shared'):v.index('static int onFault')])
