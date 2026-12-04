# tig-recomp-macOS

A static recompiler that turns the 32-bit Intel macOS build of **The Impossible Game** (Steam) into C, plus a runtime,
so the game builds and runs natively on **macOS Apple Silicon (arm64)** with Metal. It also runs the game's level
editor with a working Test button and supports Steam launching.

> This was made with Claude. Everything is thoroughly tested on a MacBook Air and I can confirm that it works, but I did not write any of this code. Turn away if you are against AI.

**Unofficial.** Not affiliated with or endorsed by Grip Digital / FlukeDude or Valve.
**No game files are included.** You need your own legitimate copy of the game on Steam. The lifter reads *your*
binary and generates the C code locally (`gen/`, git-ignored); the runtime maps the game's data from your install.
Steamworks SDK files are not included either; get `libsteam_api.dylib` (arm64) from Valve's SDK yourself.
## Status
Working on macOS arm64: boot, menus, gameplay, audio, Steam init, launching from Steam, native folder picker, custom
levels, and the Java level editor (Test button is fuctional). 
## Requirements
* macOS on Apple Silicon, Xcode command line tools, Python 3
* `brew install sdl2 libvorbis mpg123 binutils` (SDL >= 2.0.12; binutils provides GNU objdump, which the lifter needs)
* The Steam copy of The Impossible Game, with Steam running
* arm64 `libsteam_api.dylib` from the Steamworks SDK (`redistributable_bin/osx`); make sure the `sdk` folder is stored in `Documents` (path is `/Users/[user]/Documents`)
* Java (any recent JDK) only for the level editor

## Build
```
git clone https://github.com/hidaimon581-bit/tig-recomp-macOS
cd tig-recomp-macOS
chmod +x *.sh
./build.sh
```
This will take a little (>5 minutes at most), please be patient.

`./build.sh` uses the game from Steam's default install location.
If you installed it in another Steam library folder, pass that path instead:
`./build.sh "/path/to/TheImpossibleGame.app/Contents/MacOS/TheImpossibleGame"`.

This reads your copy of the game binary, lifts it to C in `gen/`, and compiles `build/tig_recomp` (the recompiled game).
It only builds; it does not start the game. 

## Steam launch option (Recommended) 
Right click The Impossible game in you Steam libery and press "Properties." Then set the game's launch option to 
```
"/Users/[user]/tig-recomp-macOS/launch.sh" %command%
```
Replace `[user]` with your real username.
It starts the game for the normal entry and the level editor (`editor.sh`) for the editor entry. `editor.sh` makes a
patched *copy* of the editor jar (`editor-patched/`) whose Test button runs `test_launch.sh`; your install is not modified.
If Steam's editor entry ignores launch options, `install_editor_hook.sh` swaps in a stub `Editor.sh` (original kept as
`Editor.sh.orig`; `--undo` restores it). Logs: `launch.log`, `editor.log`.

## Test Run via Terminal
```
build/tig_recomp "$HOME/Library/Application Support/Steam/steamapps/common/TheImpossibleGame/TheImpossibleGame.app/Contents/MacOS/TheImpossibleGame"
```
`tig_recomp` contains no game data. At startup it loads the game's code layout and data segments from the original
binary you pass, and the game's assets from that app's `Resources` folder, so a legitimate installed copy is required
every time you run it. Steam's launch option (above) runs this for you; run it by hand only for testing (then also
`./config.sh` first, so the Steam settings are set).

## Known gaps
Steam overlay depends on Steam's macOS overlay supporting this Metal window; virtual-base offsets in type_info (none hit so far); one-phase unwinding.

## Tests (Linux or macOS, no window)
`HEADLESS_TEST=1 ./build.sh <binary>`, then `TIG_APP=/path/to/TheImpossibleGame.app ./test/run_tests.sh`.
Env: `TIG_HEADLESS_FRAMES`, `TIG_HEADLESS_KEYS="560:return,700:up:40"`, `TIG_DUMP_FRAMES=40,500`, `TIG_TRACE_EXC=1`,
`TIG_LIB_DIR`, `TIG_RESOURCES`, `TIG_STEAM_LIB`, `TIG_TRACE_AUDIO=1` (log music/OpenAL calls), `TIG_TRACE_STEAM=1` (log Steam calls), `TIG_NO_OVERLAY=1`,
`TIG_AL_SPLIT=<bytes>` (music buffers above this size, default 16 MiB, are split into queued parts; see `src/shims_al.c`).

## License
MIT for the code in this repository (see `LICENSE`). The game, its assets and Steamworks belong to their owners.
