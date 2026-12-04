#!/bin/bash
# Run by the editor's Test button (instead of the old 32-bit executable). The editor starts it in the game folder with:
#   log level editorcache/test
DIR="$(cd "$(dirname "$0")" && pwd)"
. "$DIR/config.sh"
GAME="$(pwd)/TheImpossibleGame.app/Contents/MacOS/TheImpossibleGame"
{ echo "=== test run $(date)"; echo "cwd: $(pwd)"; echo "args: $*"; } >> "$DIR/launch.log"
OVL="$(overlay_lib)"
if [ -n "$OVL" ]; then export DYLD_INSERT_LIBRARIES="$OVL"; fi
exec "$DIR/build/tig_recomp" "$GAME" "$@" 2>> "$DIR/launch.log"
