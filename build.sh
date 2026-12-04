#!/bin/sh
# Usage: ./build.sh [/path/to/TheImpossibleGame.app/Contents/MacOS/TheImpossibleGame]
#        (without a path, the default Steam install location is used)
# Needs: python3, GNU objdump with i386 support (macOS: `brew install binutils`, OBJDUMP=.../gobjdump), a C compiler.
# macOS also needs SDL2 (`brew install sdl2 libvorbis mpg123`); a headless build (no window/audio) is produced elsewhere.
# Env: SKIP_LIFT=1 reuse gen/;  JOBS=n parallel jobs (use 1 for readable errors);  HEADLESS_TEST=1 also build build/tig_headless
set -e
BIN="${1:-$HOME/Library/Application Support/Steam/steamapps/common/TheImpossibleGame/TheImpossibleGame.app/Contents/MacOS/TheImpossibleGame}"
[ -f "$BIN" ] || { echo "game not found at: $BIN"; echo "usage: $0 [path to TheImpossibleGame.app/Contents/MacOS/TheImpossibleGame]"; exit 2; }
echo "game binary: $BIN"
if [ -z "$SKIP_LIFT" ]; then
  if [ -z "$OBJDUMP" ]; then
    for c in gobjdump /opt/homebrew/opt/binutils/bin/objdump /opt/homebrew/opt/binutils/bin/gobjdump /usr/local/opt/binutils/bin/objdump objdump; do
      if command -v "$c" >/dev/null 2>&1 && "$c" --version 2>&1 | grep -q "GNU"; then OBJDUMP="$(command -v "$c")"; break; fi
    done
  fi
  [ -n "$OBJDUMP" ] || { echo "GNU objdump not found (macOS's own objdump can't be used). Run: brew install binutils" >&2; exit 1; }
  echo "using objdump: $OBJDUMP"
  OBJDUMP="$OBJDUMP" python3 lift.py "$BIN" gen
fi
CC=${CC:-cc}; ARCH=""; DEFS=""; LIBS="-lm -lpthread -lz"; GPU="src/gpu_null.c"; METAL=""
if [ "$(uname -s)" = Darwin ]; then
  ARCH="-arch arm64"; SDLC=$(sdl2-config --cflags 2>/dev/null || pkg-config --cflags sdl2); SDLL=$(sdl2-config --libs 2>/dev/null || pkg-config --libs sdl2)
  DEFS="-DTIG_HAVE_SDL2 -DTIG_HAVE_OPENAL $SDLC"; LIBS="$LIBS $SDLL -framework OpenAL -framework Metal -framework QuartzCore -framework Foundation -framework AppKit"
  GPU=""; METAL=1
else
  LIBS="$LIBS -ldl"
fi
FLAGS="$ARCH $DEFS -std=gnu11 -O1 -w -fno-strict-aliasing -Iinclude -Isrc -Igen -Ibuild"
mkdir -p build; rm -f build/*.o build/shims_present.h
objname() { echo "build/$(echo "$1" | tr / _).o"; }
compile_all() { for f in "$@"; do echo "$f"; done | xargs -P"${JOBS:-8}" -I{} sh -c "$CC $FLAGS -c {} -o build/\$(echo {} | tr / _).o"; }

# 1. runtime + shims first, so we can see which import shims exist
: > build/shims_present.h
compile_all src/rt.c src/png.c src/gl1.c src/shims_libc.c src/shims_cxx.c src/shims_sdl.c src/shims_al.c src/shims_misc.c src/shims_codec.c src/main.c $GPU
[ -z "$METAL" ] || $CC $ARCH $DEFS -O1 -w -fobjc-arc -Iinclude -Isrc -c src/gpu_metal.m -o build/src_gpu_metal.m.o
# 2. which shim_* functions are defined? (the import table must only reference those)
nm -g build/src_*.o 2>/dev/null | awk '$2=="T"{print $3}' | sed -E 's/^_(shim)/\1/' | grep '^shim' | sort -u | sed 's/.*/#define HAVE_&/' > build/shims_present.h
echo "implemented import shims: $(wc -l < build/shims_present.h)"
# 3. the lifted game
compile_all gen/*.c
$CC $ARCH build/*.o -o build/tig_recomp $LIBS
echo "built build/tig_recomp"
if [ "$(uname -s)" = Darwin ]; then
  # Wrap the binary in an app bundle so the Dock shows the game's name and icon. The icon is copied from your
  # installed game (it is the game's artwork, so it is not part of this repository).
  APPB="build/The Impossible Game.app"; rm -rf "$APPB"; mkdir -p "$APPB/Contents/MacOS" "$APPB/Contents/Resources"
  cp build/tig_recomp "$APPB/Contents/MacOS/tig_recomp"
  ICON="$(dirname "$BIN")/../Resources/AppIcon.icns"
  if [ -f "$ICON" ]; then cp "$ICON" "$APPB/Contents/Resources/AppIcon.icns"; else echo "note: $ICON not found; the Dock will show a generic icon"; fi
  cat > "$APPB/Contents/Info.plist" <<'PLIST'
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
  <key>CFBundleName</key><string>The Impossible Game</string>
  <key>CFBundleDisplayName</key><string>The Impossible Game</string>
  <key>CFBundleExecutable</key><string>tig_recomp</string>
  <key>CFBundleIconFile</key><string>AppIcon</string>
  <key>CFBundleIdentifier</key><string>io.github.tig-recomp-macos</string>
  <key>CFBundlePackageType</key><string>APPL</string>
  <key>CFBundleInfoDictionaryVersion</key><string>6.0</string>
  <key>CFBundleShortVersionString</key><string>1.0</string>
  <key>NSHighResolutionCapable</key><true/>
</dict>
</plist>
PLIST
  codesign --force --sign - "$APPB" >/dev/null 2>&1 || true   # ad-hoc signature covering Info.plist (no hardened runtime, so the Steam overlay can still load)
  echo "built $APPB"
fi
if [ -n "$HEADLESS_TEST" ]; then   # test-only binary: Steam-gate test double, no window/audio (see README)
  $CC -std=gnu11 -O1 -w -DTIG_TEST_HARNESS -Iinclude -Isrc -c src/shims_misc.c -o build/th_misc.o
  $CC $(ls build/*.o | grep -v -e src_shims_misc -e th_misc) build/th_misc.o -o build/tig_headless $LIBS && echo "built build/tig_headless"
fi
