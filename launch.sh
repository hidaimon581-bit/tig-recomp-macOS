#!/bin/bash
# Steam launch option:   "/full/path/to/recomp/launch.sh" %command%
# Steam passes the entry it is starting: the game (.app / its executable) or the level editor (Editor.sh).
DIR="$(cd "$(dirname "$0")" && pwd)"
. "$DIR/config.sh"
{ echo "=== $(date)"; echo "args ($#): $*"; echo "cwd: $(pwd)"; env | grep -i -E "^(Steam|DYLD|SteamOverlay)" | sed "s/^/env: /"; } >> "$DIR/launch.log"
# the level editor may arrive as Editor.sh, or as "sh/bash Editor.sh", or as a path containing "Editor"
for a in "$@"; do
  case "$a" in
    *Editor.sh|*Editor*)
      echo "-> editor ($a)" >> "$DIR/launch.log"
      exec "$DIR/editor.sh" "$a" ;;
  esac
done
APP="$1"
case "$APP" in
  *.app) APP="$APP/Contents/MacOS/TheImpossibleGame" ;;
esac
echo "using: $APP" >> "$DIR/launch.log"
OVL="$(overlay_lib)"
echo "overlay: ${OVL:-not found (or not arm64)}" >> "$DIR/launch.log"
if [ -n "$OVL" ]; then
  DYLD_INSERT_LIBRARIES="$OVL" "$DIR/build/tig_recomp" "$APP" >> "$DIR/launch.log" 2>&1
else
  "$DIR/build/tig_recomp" "$APP" >> "$DIR/launch.log" 2>&1
fi
echo "exit code: $?" >> "$DIR/launch.log"
