#!/usr/bin/env bash
# Builds Wine with the web CPU: make.sh <ios-tools checkout> [steps: patch ntdll fex host link]. Uses the Docker volumes of wine/make.sh there, whose
# files stay as they are: all changes go to a volume of our own that lies on top.
set -e
cd "$(dirname "$0")"
export MSYS_NO_PATHCONV=1
TOOLS=$(cygpath -m "$1"); shift
OURS=$(cygpath -m "$PWD/.."); mkdir -p out
docker run --rm --privileged -v ios-wine-work:/lower:ro -v ios-wine-fexwasm:/upper -v ios-wine-work-out:/built:ro -v "$TOOLS/wine:/tools:ro" -v "$OURS:/fexwasm:ro" -v "$OURS/../pieces:/pieces:ro" \
  -v "$(cygpath -m "$PWD/out"):/to" droiddeck-ios-wine bash /fexwasm/wine/inside.sh "$@"
