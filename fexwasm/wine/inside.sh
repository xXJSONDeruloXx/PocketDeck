#!/bin/bash
# In the container, see make.sh.
set -e
mkdir -p /upper/work/{up,tmp} /upper/ours/{up,tmp} /work /ours
mount -t overlay overlay -o lowerdir=/lower,upperdir=/upper/work/up,workdir=/upper/work/tmp /work
mount -t overlay overlay -o lowerdir=/tools,upperdir=/upper/ours/up,workdir=/upper/ours/tmp /ours
mkdir -p /ours/out && cp -ru /built/. /ours/out/
R=/work/Madeira O=/work/obj J=$(nproc)
cd $R
patch() { python3 /fexwasm/wine/patch.py /lower/Madeira $R && python3 /pieces/patch.py $R/FEX /lower/Madeira/FEX && { cmp -s /to/library.S $R/FEX/FEXCore/Source/Interface/Core/Pieces/library.S || cp /to/library.S $R/FEX/FEXCore/Source/Interface/Core/Pieces/; } && cp /tools/link.sh /ours/link.sh && sed -i "s/for n in UIKit Foundation/for n in WebKit UIKit Foundation/" /ours/link.sh; }
guest() { /opt/llvm-mingw/bin/i686-w64-mingw32-clang -O1 -Wall /fexwasm/test/guest.c -o /to/guest32.exe -luser32 && /opt/llvm-mingw/bin/i686-w64-mingw32-clang -O1 -Wall /fexwasm/test/draw.c -o /to/draw32.exe -ld3d11 -ld3dcompiler_47 -luser32 -luuid -ldxguid && /opt/llvm-mingw/bin/i686-w64-mingw32-clang -O1 -Wall /fexwasm/test/text.c -o /to/text32.exe -luser32 -lgdi32 && /opt/llvm-mingw/bin/i686-w64-mingw32-clang -O2 -march=pentium -Wall /fexwasm/test/x87.c -o /to/x8732.exe; }
host() {
  local f F=(-arch arm64 -miphoneos-version-min=17.0 -O2 -std=c++20 -fobjc-arc -fblocks -Wno-everything -I$O/fexwasm)
  mkdir -p $O/fexwasm && python3 /fexwasm/wine/later.py wine/dlls/opengl32 > $O/fexwasm/later.h || return 1
  for f in wine/host.mm runtime.cpp; do xcrun clang++ "${F[@]}" -c /fexwasm/$f -o $O/fexwasm-$(basename $f).o || return 1; done
}
ntdll() { bash /ours/inside.sh ntdll || { grep -h -A3 "error:" build/ntdll-unix/obj/*.err | head -30; return 1; }; }
fex() {
  bash build/fex-wow64/build.sh > /tmp/fex.log 2>&1 || { grep -E 'error|FAILED' -A3 /tmp/fex.log | cut -c1-300 | head -40; return 1; }
  mkdir -p /to/arm64 && /opt/llvm-mingw/bin/llvm-strip -o /to/arm64/libwow64fex.dll FEX/build-wow64/Bin/libwow64fex.dll
}
# Wine's own files for ARM64, see arm64.txt
pe() {
  local B=wine/build-tools f all=
  for f in $(grep -v '^#' /fexwasm/wine/arm64.txt); do
    f=$(grep -m1 -oE "^(dlls|programs)/[^ :]*/aarch64-windows/$f:" $B/Makefile) && all="$all ${f%:}" || echo "no rule for one of arm64.txt after $all" | tail -c 60
  done
  make -C $B -k -j$J $all > /tmp/pe.log 2>&1 || grep -E 'error|[*][*][*]' /tmp/pe.log | head -20
  mkdir -p /to/arm64; for f in $all; do /opt/llvm-mingw/bin/llvm-strip --strip-debug -o /to/arm64/${f##*/} $B/$f; done
}
dxmt() { bash /ours/inside.sh dxmt; }
link() { bash /ours/inside.sh link && cp /ours/out/libwindows.dylib /ours/out/windows.state /to/; }
# "a+b" runs a and b at the same time.
for steps in "$@"; do
  echo "=== $steps"
  jobs=
  for step in ${steps//+/ }; do $step & jobs="$jobs $!"; done
  for j in $jobs; do wait $j || { echo "failed in: $steps"; exit 1; }; done
done
ls -la /to
