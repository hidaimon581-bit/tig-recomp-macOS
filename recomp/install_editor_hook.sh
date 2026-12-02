#!/bin/bash
# Use this if Steam's "Level Editor" entry ignores the launch option and runs the game's own Editor.sh directly.
# It replaces Editor.sh with a tiny stub that starts our editor.sh (the original is saved as Editor.sh.orig).
# Steam's "Verify integrity of game files" will restore the original; just run this again afterwards.
# usage: ./install_editor_hook.sh [game folder]    (undo: ./install_editor_hook.sh --undo)
DIR="$(cd "$(dirname "$0")" && pwd)"
GAMEDIR="${2:-${1:-$HOME/Library/Application Support/Steam/steamapps/common/TheImpossibleGame}}"
ES="$GAMEDIR/TheImpossibleGame.app/Contents/Resources/Editor.sh"
[ "$1" = "--undo" ] && GAMEDIR="${2:-$HOME/Library/Application Support/Steam/steamapps/common/TheImpossibleGame}" && ES="$GAMEDIR/TheImpossibleGame.app/Contents/Resources/Editor.sh"
[ -f "$ES" ] || ES="$GAMEDIR/Editor.sh"
[ -f "$ES" ] || { echo "Editor.sh not found under: $GAMEDIR"; exit 1; }
if [ "$1" = "--undo" ]; then [ -f "$ES.orig" ] && cp "$ES.orig" "$ES" && echo restored; exit 0; fi
[ -f "$ES.orig" ] || cp "$ES" "$ES.orig"
printf '#!/bin/bash\nexec "%s/editor.sh" "$0"\n' "$DIR" > "$ES"
chmod +x "$ES"; echo "installed hook in $ES"
