#!/usr/bin/env bash
# build.sh: builds build/PocketDeck.ipa, unsigned; the tool that installs it on an iPhone signs it. Works with Xcode on a Mac and with LLVM and an
# iPhoneOS SDK (src/sdks/*.sdk, or SDK=) elsewhere.
#   build.sh code       only the code that dev.sh copies to the phone: build/app.dylib and build/libMacShim.dylib
#   VERSION=1.2.3 build.sh
#   PIECES=<library.S>  makes that library of signed pieces (pieces/) into pieces.dylib and puts Steam's loader into app.dylib. With STANDALONE=<folder> as well the result is
#                       build/PocketDeck-appstore.ipa: the app that needs no unlock and has nothing of it, see app/pack.py. tools/check_appstore.py looks through it.
#   APP_NAME=, BUNDLE_ID=  another name for the app
set -e
cd "$(dirname "$0")"
here=$(pwd -W 2>/dev/null || pwd)  # with a drive on Windows
export MSYS_NO_PATHCONV=1
if command -v xcrun >/dev/null; then
  CC=(xcrun --sdk iphoneos clang) NM=(xcrun nm) PY=python3
else
  SDK=${SDK:-$(ls -d src/sdks/*.sdk | sort -V | tail -n 1)}
  if command -v cygpath >/dev/null; then LLVM=${LLVM:-/c/Program Files/LLVM/bin} PY=${PY:-./venv/Scripts/python.exe} EXE=.exe
  else LLVM=${LLVM:-$(dirname "$(readlink -f "$(command -v clang)")")} PY=${PY:-python3}; cygpath() { echo "$2"; }; fi
  CC=("$LLVM/clang" -isysroot "$SDK" -fuse-ld=lld) NM=("$LLVM/llvm-nm")
fi
FLAGS=(--target=arm64-apple-ios16.0 -fobjc-arc -O1 -g0 -Wall -Wno-incompatible-library-redeclaration -Wno-arc-performSelector-leaks -Wno-unused-command-line-argument -Iapp -Iapp/cef)
LIB=(-dynamiclib -undefined dynamic_lookup -Wl,-adhoc_codesign -Wl,-rpath,@loader_path -Wl,-rpath,@loader_path/links -Wl,-rpath,@executable_path/Frameworks)
FRAMEWORKS=(-framework UIKit -framework Foundation -framework CoreFoundation -framework CoreGraphics -framework CoreText -framework QuartzCore -framework Metal
  -framework IOSurface -framework GameController -framework CoreHaptics -framework AVFAudio -framework AudioToolbox -framework MediaPlayer -framework WebKit -framework Network -framework Security -framework UniformTypeIdentifiers)
SHIM=(MacShim MacIpc SdlShim SdlWindows DeckPad SteamInput MacAbsent MacFiles MacDraw MacAudio)   # what a Mac has and an iPhone lacks
APP=(App CefHost WebHost BrowserView WebServer MenuPad MetalFix ValveLoad Leaks Games Proton Controls Gamescope)
SHELL_PARTS=(shell Setup OwnGames Storage ValveUpdate Unlock)                                 # the signed program
O=build
[ -z "$STANDALONE" ] || { [ -n "$PIECES" ] || { echo "STANDALONE needs PIECES"; exit 1; }; O=build/standalone FLAGS+=(-DPUBLIC_ONLY) SHELL_PARTS=(shell Setup OwnGames Storage ValveUpdate) APP=(${APP[@]/MetalFix/}); }  # without the unlock, and with nothing that Apple does not publish
APP_NAME=${APP_NAME:-PocketDeck}; export APP_NAME; FLAGS+=(-DAPP_NAME="\"$APP_NAME\"")
own() { echo "@rpath/$1$([ -z "$STANDALONE" ] && echo .dylib || echo ".framework/$1")"; }  # where one of the app's libraries is in it
mkdir -p build $O
[ "$(cat $O/name 2>/dev/null)" = "$APP_NAME" ] || { rm -f $O/*.o; echo "$APP_NAME" > $O/name; }
rm -f build/failed

jobs=()
for f in "${SHIM[@]}" "${APP[@]}" "${SHELL_PARTS[@]}"; do
  [ $O/$f.o -nt app/$f.m ] && [ -z "$(find app wine -maxdepth 1 \( -name '*.h' -o -name '*.js' \) -newer $O/$f.o)" ] && continue
  { "${CC[@]}" "${FLAGS[@]}" -c app/$f.m -o $O/$f.o || { rm -f $O/$f.o; touch build/failed; }; } & jobs+=($!)
done
for j in "${jobs[@]}"; do wait "$j"; done
[ ! -e build/failed ]
get() {  # get <folder> <repository> <commit or tag>
  [ "$(cat $1/.version 2>/dev/null)" = "$3" ] && return
  rm -rf "$1"; mkdir -p "$1"
  curl -fsSL "https://codeload.github.com/$2/tar.gz/$3" | tar xz -C "$1" --strip-components=1 && echo "$3" > "$1/.version"
}
. app/mangohud/build.sh
. app/sdl/build.sh
mango
sdl
objects() { for f in "$@"; do echo $O/$f.o; done; }

# Stand-ins for the Mac functions that Valve's libraries name and that nothing above has
"${NM[@]}" -gjU $(objects "${SHIM[@]}") | grep '^_' | sort -u > build/have.txt
sed 's/_REAL$//' build/sdl/names.txt >> build/have.txt
grep -v ${STANDALONE:+-e ^_pthread_jit_} -e '^$' app/stand-ins.txt > build/stand-ins.txt
$PY app/genstubs.py build/stand-ins.txt build/have.txt build/Stubs.m app/stand-ins-data.txt >/dev/null
"${CC[@]}" "${FLAGS[@]}" "${LIB[@]}" "${FRAMEWORKS[@]}" -install_name $(own libMacShim) $(objects "${SHIM[@]}") build/Stubs.m "${SDL[@]}" -framework CoreMotion -Wl,-dead_strip -o build/libMacShim.dylib
PARTS=()
if [ -n "$PIECES" ]; then
  native() { if command -v cygpath >/dev/null; then cygpath -m "$1"; else echo "$1"; fi; }
  CXX=("${CC[@]}" -x c++ --target=arm64-apple-ios16.0 -std=c++20 -O2 -DPIECES_MAC -DPIECES_APP -DPIECES_NO_TEST -Wno-deprecated -Ipieces -Ipieces/mac)
  ASM=("${CC[@]}" --target=arm64-apple-ios16.0)
  [ "$(cat build/pieces.from 2>/dev/null)" = "$PIECES" ] && [ build/pieces-library.o -nt "$PIECES" ] || { "${ASM[@]}" -c "$(native "$PIECES")" -o build/pieces-library.o; echo "$PIECES" > build/pieces.from; }
  "${ASM[@]}" -c pieces/mac/enter.S -o build/pieces-enter.o
  "${CXX[@]}" -c pieces/pieces.cpp -o build/pieces.o
  "${CXX[@]}" -c pieces/mac/valve.cpp -o build/pieces-valve.o
  "${CC[@]}" --target=arm64-apple-ios16.0 "${LIB[@]}" -install_name $(own pieces) build/pieces-library.o build/pieces.o -lc++ -o build/pieces.dylib
  PARTS=(build/pieces-enter.o build/pieces-valve.o build/pieces.dylib -framework Security -framework SystemConfiguration -lobjc)
fi
"${CC[@]}" "${FLAGS[@]}" "${LIB[@]}" "${FRAMEWORKS[@]}" -install_name $(own app) $(objects "${APP[@]}") "${MANGO[@]}" "${PARTS[@]}" -lc++ -lz -o build/app.dylib
[ "$1" = code ] && exit

sign() {
  if command -v codesign >/dev/null; then codesign -f -s - --entitlements app/PocketDeck.entitlements build/PocketDeck
  else $PY app/sign.py build/PocketDeck PocketDeck app/PocketDeck.entitlements; fi
}
if [ -n "$STANDALONE" ]; then
  "${CC[@]}" "${FLAGS[@]}" "${FRAMEWORKS[@]}" -Wl,-export_dynamic -Wl,-adhoc_codesign -Wl,-dead_strip $(objects "${SHELL_PARTS[@]}") -lz -o build/PocketDeck
  sign
  $PY app/pack.py "build/$APP_NAME-appstore.ipa" "${VERSION:-0.0.0}"
  $PY tools/check_appstore.py "build/$APP_NAME-appstore.ipa"
  exit
fi

# The helper that unlocks the app, and its Rust part, of which the app has the pairing
export CARGO_TARGET_DIR=$here/build/unlock-ios IPHONEOS_DEPLOYMENT_TARGET=16.0
if [ -n "$SDK" ]; then export SDKROOT=$(cd "$SDK" && { pwd -W 2>/dev/null || pwd; }) CC_aarch64_apple_ios=$(cygpath -m "$LLVM/clang$EXE") AR_aarch64_apple_ios=$(cygpath -m "$LLVM/llvm-ar$EXE"); fi
cargo build -q --release --target aarch64-apple-ios --manifest-path unlock/Cargo.toml
RUST=(build/unlock-ios/aarch64-apple-ios/release/libunlock.a -framework Security -framework SystemConfiguration -Wl,-dead_strip -Wl,-S -Wl,-x)
"${CC[@]}" "${FLAGS[@]}" -framework Foundation -Wl,-e,_NSExtensionMain -fapplication-extension unlock/helper.m "${RUST[@]}" -o build/UnlockHelper
"${CC[@]}" "${FLAGS[@]}" "${FRAMEWORKS[@]}" -framework Network -Wl,-export_dynamic -Wl,-adhoc_codesign $(objects "${SHELL_PARTS[@]}") "${RUST[@]}" -lz -o build/PocketDeck
# Tools that install the app ask Apple for the rights that they find here. iloader gives this one by itself.
sign
# With Steam's signed files the package must not be mistaken for one to publish.
$PY app/pack.py "build/PocketDeck${LOCAL_SIGNED_STEAM:+-local}.ipa" "${VERSION:-0.0.0}"
