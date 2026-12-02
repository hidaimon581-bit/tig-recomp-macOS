#!/bin/bash
# Starts the level editor with its "Test" button wired to the recompiled game.
# usage: editor.sh [path/to/Editor.sh]      (run from anywhere; Steam's "Level Editor" entry goes through launch.sh)
DIR="$(cd "$(dirname "$0")" && pwd)"
# Steam is an Intel app, so anything it starts runs under Rosetta, where Apple's python3 stub fails. Re-run natively.
if [ "$(uname -m)" = "x86_64" ] && [ "$(sysctl -n hw.optional.arm64 2>/dev/null)" = "1" ] && [ -z "$TIG_NATIVE" ]; then
  export TIG_NATIVE=1; exec /usr/bin/arch -arm64 /bin/bash "$0" "$@"
fi
. "$DIR/config.sh"
if [ -n "$1" ]; then
  GAMEDIR="$(cd "$(dirname "$1")" && pwd)"
  case "$GAMEDIR" in */TheImpossibleGame.app/Contents/Resources) GAMEDIR="${GAMEDIR%/TheImpossibleGame.app/Contents/Resources}" ;; esac
else GAMEDIR="${TIG_GAME_DIR:-$HOME/Library/Application Support/Steam/steamapps/common/TheImpossibleGame}"; fi
ORIG="$GAMEDIR/TheImpossibleGame.app/Contents/Resources/editor"

LOG="$DIR/editor.log"; echo "=== $(date)  game dir: $GAMEDIR" >> "$LOG"
[ -f "$ORIG/TheImpossibleGameEditor.jar" ] || { echo "Editor jar not found in: $ORIG" >> "$LOG"; exit 1; }

# find Java (same search as the game's own Editor.sh)
if [ -n "$JAVA_HOME" ] && [ -x "$JAVA_HOME/bin/java" ]; then JAVA="$JAVA_HOME/bin/java"
elif command -v java >/dev/null 2>&1 && java -version >/dev/null 2>&1; then JAVA="$(command -v java)"
elif [ -x "$(/usr/libexec/java_home 2>/dev/null)/bin/java" ]; then JAVA="$(/usr/libexec/java_home)/bin/java"
else
  echo "Java not found" >> "$LOG"
  /usr/bin/osascript -e 'display alert "Java is required for the level editor" message "Install a Java runtime (for example Temurin from adoptium.net), then open the editor again."' >/dev/null 2>&1
  exit 1
fi

# patched copy of the editor whose Test button runs test_launch.sh instead of the old 32-bit executable
PATCHED="$DIR/editor-patched"; mkdir -p "$PATCHED"
if [ ! -f "$PATCHED/TheImpossibleGameEditor.jar" ] || [ "$ORIG/TheImpossibleGameEditor.jar" -nt "$PATCHED/TheImpossibleGameEditor.jar" ] || [ "$DIR/test_launch.sh" -nt "$PATCHED/TheImpossibleGameEditor.jar" ]; then
  python3 "$DIR/tools/patch_editor_jar.py" "$ORIG/TheImpossibleGameEditor.jar" "$PATCHED/TheImpossibleGameEditor.jar" "$DIR/test_launch.sh" >> "$LOG" 2>&1 || { echo "patching failed (see $LOG)" >&2; exit 1; }
fi
ln -sfn "$ORIG/lib" "$PATCHED/lib"

cd "$GAMEDIR" || exit 1
echo "Launching editor with $JAVA" >> "$LOG"
"$JAVA" -jar "$PATCHED/TheImpossibleGameEditor.jar" >> "$LOG" 2>&1
echo "editor exited: $?" >> "$LOG"
