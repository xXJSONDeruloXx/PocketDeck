# SPDX-License-Identifier: GPL-3.0-only
set -eo pipefail
for f in build.sh wine/{make,inside}.sh app/{sdl,mangohud}/build.sh; do bash -n "$f"; done
for t in driver_stamp sign pin_steam crt_result session_threads; do python3 "tools/test_$t.py"; done
for t in channel collect owners messages turns release borrow flush; do node "fexwasm/test/$t.mjs"; done
