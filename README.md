# tig-recomp-macOS

A static recompiler that turns the 32-bit Intel macOS build of **The Impossible Game** (Steam) into C, plus a runtime,
so the game builds and runs natively on **macOS Apple Silicon (arm64)** with Metal. It also runs the game's level
editor with a working Test button and supports Steam launching.

> **Unofficial.** Not affiliated with or endorsed by Grip Digital / FlukeDude or Valve.
> **No game files are included.** You need your own legitimate copy of the game on Steam. The lifter reads *your*
> binary and generates the C code locally (`gen/`, git-ignored); the runtime maps the game's data from your install.
> Steamworks SDK files are not included either; get `libsteam_api.dylib` (arm64) from Valve's SDK yourself.

> This was made with Claude. Everything is thoroughly tested on a MacBook Air and I can confirm that it works, but I did not write any of this code. Turn away if you are against AI.
## Status
Working on macOS arm64: boot, menus, gameplay, audio, Steam init, launching from Steam, native folder picker, custom
levels, and the Java level editor (Test button). Steam stats and achievements are forwarded to the SDK's flat API; the overlay is injected by `launch.sh` when an arm64
`gameoverlayrenderer.dylib` is found (Metal support in the overlay is up to Steam).

## Requirements
* macOS on Apple Silicon, Xcode command line tools, Python 3
* `brew install sdl2 libvorbis mpg123 binutils` (SDL >= 2.0.12; binutils provides GNU objdump, which the lifter needs)
* The Steam copy of The Impossible Game, with Steam running
* arm64 `libsteam_api.dylib` from the Steamworks SDK (`redistributable_bin/osx`); set `TIG_STEAM_LIB` in `config.sh`
* Java (any recent JDK) only for the level editor

## Build
Run everything from inside the project folder (`build.sh` uses paths relative to it).
```
git clone https://github.com/hidaimon581-bit/tig-recomp-macOS
cd tig-recomp-macOS
chmod +x *.sh
./build.sh
$HOME/Library/Application Support/Steam/steamapps/common/TheImpossibleGame/TheImpossibleGame.app/Contents/MacOS/TheImpossibleGame
```
`./build.sh` uses the game from Steam's default install location.
If you installed it in another Steam library folder, pass that path instead, in quotes because of the spaces:
`./build.sh "/path/to/TheImpossibleGame.app/Contents/MacOS/TheImpossibleGame"`.

This reads your copy of the game binary, lifts it to C in `gen/`, and compiles `build/tig_recomp` (the recompiled game).
It only builds; it does not start the game. `build.sh` finds GNU objdump automatically (or set `OBJDUMP`).
`SKIP_LIFT=1 ./build.sh` reuses `gen/` after the first build (enough when only `src/` changed).

## Run
```
build/tig_recomp "$HOME/Library/Application Support/Steam/steamapps/common/TheImpossibleGame/TheImpossibleGame.app/Contents/MacOS/TheImpossibleGame"
```
`tig_recomp` contains no game data. At startup it loads the game's code layout and data segments from the original
binary you pass, and the game's assets from that app's `Resources` folder, so a legitimate installed copy is required
every time you run it. Steam's launch option (below) runs this for you; run it by hand only for testing (then also
`. ./config.sh` first, so the Steam settings are set).

## Steam launch option
Set the game's launch option to
```
"/full/path/to/tig-recomp-macOS/launch.sh" %command%
```
It starts the game for the normal entry and the level editor (`editor.sh`) for the editor entry. `editor.sh` makes a
patched *copy* of the editor jar (`editor-patched/`) whose Test button runs `test_launch.sh`; your install is not modified.
If Steam's editor entry ignores launch options, `install_editor_hook.sh` swaps in a stub `Editor.sh` (original kept as
`Editor.sh.orig`; `--undo` restores it). Logs: `launch.log`, `editor.log`.

## What is verified (and how)
| Layer | Evidence |
|---|---|
| Lifter semantics (ALU/shift/mul/move/cmov/setcc, flags) | `test/difftest.py`: 104 forms vs real x86 hardware, 0 mismatches |
| C++ runtime (rb-tree, COW string, exceptions, dynamic_cast, ifstream/istream) | `test/cxxtest.c`: all pass (60k-op rb-tree model check with invariants) |
| PNG decoder | byte-identical to an independent reference on real textures |
| Whole game | `test/headless_smoke.sh`: 14 checks incl. pixels of frames the *recompiled game* rendered: Grip Games logo, main menu (title glow, 7 entries, bars), gameplay (orange cube, spike, gradient, "Attempt 1" -> death -> "Attempt 2") |
| Exceptions in the real game | game throws/catches `FileNotFoundException` for missing settings.ini/save.bin through lifted frames |
| Audio decoding | game's `dlopen`/`dlsym` of libvorbisfile/libmpg123 served by marshalling shims; `ov_open_callbacks/ov_info/ov_clear` ran against the host library |

Not hardware-verified: scalar SSE/x87 (exercised by gameplay, but not diffed against hardware), string ops, lock-prefixed ops.

## Architecture
* `lift.py` - Mach-O loader, function discovery (FDEs, symbols, call/jump targets; inline jump tables excluded; decoder
  resync), x86->C lifter, LSDA (exception table) parser, dyld bind-opcode parser. Landing pads are labels in their
  function; calls check `c->unwind` and resume pads or propagate.
* `src/rt.c` loader/dispatcher/guest heap; `shims_libc.c` libc/libm/stdio/pthreads; `shims_cxx.c` libstdc++ ABI + exception
  runtime on the original i386 layouts; `shims_sdl.c` SDL2/SDL_image; `shims_al.c` OpenAL; `shims_codec.c` vorbis/mpg123;
  `shims_misc.c` Steam/Carbon stubs; `gl1.c` OpenGL 1.x immediate-mode emulation -> `gpu.h` triangle batches.
* GPU backends: `gpu_null.c` (headless; optional software rasterizer dumping PPM frames), `gpu_metal.m` (macOS).
* Guest code and data are never shipped: the loader maps the segments from your own copy at runtime.

## Steam
`tig_recomp` forwards `SteamAPI_Init/RestartAppIfNecessary/RunCallbacks/Shutdown` to a real **arm64** `libsteam_api`
(set `TIG_STEAM_LIB`, default `libsteam_api.dylib`; the one in the app bundle is not arm64). If Steam is not running, init
fails exactly as in the original ("Steam must be running"). Not done: callback registration and the
SteamUserStats/SteamUtils interface objects are inert, so achievements/stats are not reported to Steam.
`build/tig_headless` (test-only, `-DTIG_TEST_HARNESS`, no window/audio/output) uses a test double for the init gate so CI
can exercise the game's own code on machines without Steam. It is never part of `tig_recomp`.

## Known gaps
Steam overlay depends on Steam's macOS overlay supporting this Metal window; virtual-base offsets in type_info (none hit so far); one-phase unwinding.

## Tests (Linux or macOS, no window)
`HEADLESS_TEST=1 ./build.sh <binary>`, then `TIG_APP=/path/to/TheImpossibleGame.app ./test/run_tests.sh`.
Env: `TIG_HEADLESS_FRAMES`, `TIG_HEADLESS_KEYS="560:return,700:up:40"`, `TIG_DUMP_FRAMES=40,500`, `TIG_TRACE_EXC=1`,
`TIG_LIB_DIR`, `TIG_RESOURCES`, `TIG_STEAM_LIB`, `TIG_TRACE_AUDIO=1` (log music/OpenAL calls), `TIG_TRACE_STEAM=1` (log Steam calls), `TIG_NO_OVERLAY=1`,
`TIG_AL_SPLIT=<bytes>` (music buffers above this size, default 16 MiB, are split into queued parts; see `src/shims_al.c`).

## License
MIT for the code in this repository (see `LICENSE`). The game, its assets and Steamworks belong to their owners.
