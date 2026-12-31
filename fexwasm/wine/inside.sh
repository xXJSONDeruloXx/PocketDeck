#!/bin/bash
# In the container, see make.sh.
set -e
mkdir -p /upper/work/{up,tmp} /upper/ours/{up,tmp} /work /ours
mount -t overlay overlay -o lowerdir=/lower,upperdir=/upper/work/up,workdir=/upper/work/tmp /work
mount -t overlay overlay -o lowerdir=/tools,upperdir=/upper/ours/up,workdir=/upper/ours/tmp /ours
mkdir -p /ours/out && cp -ru /built/. /ours/out/
R=/work/Madeira O=/work/obj J=$(nproc)
cd $R
patch() { python3 /fexwasm/wine/patch.py /lower/Madeira $R && python3 /pieces/patch.py $R/FEX /lower/Madeira/FEX && { cmp -s /to/library.S $R/FEX/FEXCore/Source/Interface/Core/Pieces/library.S || cp /to/library.S $R/FEX/FEXCore/Source/Interface/Core/Pieces/; } && cp /tools/link.sh /ours/link.sh && cp /fexwasm/wine/public.m /ours/ && sed -i "s/for n in UIKit Foundation/for n in WebKit UIKit Foundation/; s/-DmainBundle=windowsBundle/& -DPUBLIC_ONLY/; s/-Wl,-dead_strip/& -Wl,-x/; s/{JITAllocator,/{/" /ours/link.sh && rm -f $O/JITAllocator.c.o; }
guest() { /opt/llvm-mingw/bin/i686-w64-mingw32-clang -O1 -Wall /fexwasm/test/guest.c -o /to/guest32.exe -luser32 && /opt/llvm-mingw/bin/i686-w64-mingw32-clang -O1 -Wall /fexwasm/test/draw.c -o /to/draw32.exe -ld3d11 -ld3dcompiler_47 -luser32 -luuid -ldxguid && /opt/llvm-mingw/bin/i686-w64-mingw32-clang -O1 -Wall /fexwasm/test/text.c -o /to/text32.exe -luser32 -lgdi32 && /opt/llvm-mingw/bin/i686-w64-mingw32-clang -O2 -march=pentium -Wall /fexwasm/test/x87.c -o /to/x8732.exe && for w in i686:32 x86_64:64; do /opt/llvm-mingw/bin/${w%:*}-w64-mingw32-clang -O1 -Wall /fexwasm/test/sync.c -o /to/sync${w#*:}.exe && /opt/llvm-mingw/bin/${w%:*}-w64-mingw32-clang -O1 -Wall /fexwasm/test/net.c -o /to/net${w#*:}.exe -lws2_32 -liphlpapi -lwinhttp -lwininet -lole32 -luuid || return 1; done; }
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
# The same for 64-bit programs, with /to/library64.S
fex64() {
  cmp -s /to/library64.S FEX/FEXCore/Source/Interface/Core/Pieces/library64.S || cp /to/library64.S FEX/FEXCore/Source/Interface/Core/Pieces/
  bash build/fex-arm64ec/build.sh > /tmp/fex64.log 2>&1 || { grep -E 'error|FAILED|undefined' -A3 /tmp/fex64.log | cut -c1-300 | head -40; tail -3 /tmp/fex64.log; return 1; }
  mkdir -p /to/arm64ec && /opt/llvm-mingw/bin/llvm-strip -o /to/arm64ec/libarm64ecfex.dll FEX/build-arm64ec/Bin/libarm64ecfex.dll
}
# Direct3D and OpenGL for 64-bit programs, in sections of 64 KB as signed.py needs them
dx64() {
  local T=$R/toolchains/llvm-mingw-20260421-ucrt-macos-universal/bin W=$R/wine D=$R/dxmt/build-pe-arm64ec L="-static -Wl,--file-alignment=4096 -Wl,--section-alignment,65536" f
  mkdir -p /to/arm64ec $W/build-arm64ec/tools/winebuild; ln -sf $W/build-tools/tools/winebuild/winebuild $W/build-arm64ec/tools/winebuild/winebuild
  (cd dxmt && meson configure $D "-Dc_link_args=$L" "-Dcpp_link_args=$L" && meson compile -C $D) > /tmp/dx64.log 2>&1 || { grep -E 'error|FAILED|ERROR' /tmp/dx64.log | head -20; tail -3 /tmp/dx64.log; return 1; }
  for f in d3d11/d3d11 dxgi/dxgi d3d10/d3d10core winemetal/winemetal d3d9/d3d9; do $T/arm64ec-w64-mingw32-strip -o /to/arm64ec/${f##*/}.dll $D/src/$f.dll; done
  make -C $W/build-arm64ec -j$J dlls/opengl32/arm64ec-windows/opengl32.dll > /tmp/gl64.log 2>&1 || { grep -E 'error|[*][*][*]' /tmp/gl64.log | head; return 1; }
  $T/llvm-strip --strip-debug -o /to/arm64ec/opengl32.dll $W/build-arm64ec/dlls/opengl32/arm64ec-windows/opengl32.dll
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
win32u() { bash /ours/inside.sh win32u; }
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
