# SPDX-License-Identifier: GPL-3.0-only
set -eo pipefail
export PYTHONHASHSEED=0 PYTHONOPTIMIZE=0
node --version
python3 --version
"${CXX:-c++}" --version
for f in build.sh wine/{make,inside}.sh app/{sdl,mangohud}/build.sh; do bash -n "$f"; done
for t in driver_stamp sign pin_steam crt_result session_threads; do python3 "tools/test_$t.py"; done
for t in channel collect owners messages turns release borrow flush; do node "fexwasm/test/$t.mjs"; done
node tools/test_composition.cjs

# Exercise the native side of the memory protocol without a Wine or FEX build.
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
cxx=( "${CXX:-c++}" -std=c++20 -O2 -pthread -I fexwasm )
"${cxx[@]}" -c fexwasm/runtime.cpp -o "$tmp/runtime.o"
for t in empty budget ranges trim; do
    echo "fexwasm/test/$t.cpp"
    "${cxx[@]}" "fexwasm/test/$t.cpp" "$tmp/runtime.o" -o "$tmp/$t"
    "$tmp/$t"
done
