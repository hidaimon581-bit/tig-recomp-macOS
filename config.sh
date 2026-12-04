# Settings shared by launch.sh, editor.sh and test_launch.sh.
# Edit TIG_STEAM_LIB if your arm64 libsteam_api.dylib lives somewhere else.
export TIG_STEAM_LIB="${TIG_STEAM_LIB:-$HOME/Documents/sdk/redistributable_bin/osx/libsteam_api.dylib}"
export SteamAppId="${SteamAppId:-251630}" SteamGameId="${SteamGameId:-251630}"
export TIG_TRACE_EXC=1

# The game executable: inside the app bundle on macOS (so the Dock shows its name and icon), else the plain binary.
TIG_EXE="$(dirname "${BASH_SOURCE[0]}")/build/The Impossible Game.app/Contents/MacOS/tig_recomp"
[ -x "$TIG_EXE" ] || TIG_EXE="$(dirname "${BASH_SOURCE[0]}")/build/tig_recomp"

# Steam overlay. Steam injects gameoverlayrenderer.dylib via DYLD_INSERT_LIBRARIES, but macOS strips that variable when
# Steam starts these scripts through /bin/bash, so overlay_env re-adds it for tig_recomp only. TIG_NO_OVERLAY=1 disables it.
overlay_lib() {
  [ -n "$TIG_NO_OVERLAY" ] && return
  # Prefer the exact list Steam wanted to inject (it passes a copy in STEAM_DYLD_INSERT_LIBRARIES); keep arm64 files only.
  local list="${TIG_OVERLAY_LIB:-$STEAM_DYLD_INSERT_LIBRARIES}" out="" f
  [ -n "$list" ] || list="$HOME/Library/Application Support/Steam/Steam.AppBundle/Steam/Contents/MacOS/gameoverlayrenderer.dylib"
  local IFS=":"
  for f in $list; do
    [ -f "$f" ] && file -b "$f" | grep -q arm64 && out="${out:+$out:}$f"
  done
  echo "$out"
}

# Your own settings (e.g. export TIG_TRACE_AUDIO=1) go in local.sh, which updates never overwrite.
[ -f "$(dirname "${BASH_SOURCE[0]}")/local.sh" ] && . "$(dirname "${BASH_SOURCE[0]}")/local.sh"
