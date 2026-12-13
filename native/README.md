# Native runtime

What runs the recompiled game in place of a GameCube or an emulator. The project's overview is in the
[main README](../README.md); working notes are in [HANDOFF.md](HANDOFF.md), the history in
[CHANGELOG-native.md](CHANGELOG-native.md).

## Host (`host/`)

| File | Does |
|---|---|
| `main.c` | Start-up, clock and events, video timing, disc, controller ports, memory card bus, DSP mailbox, main loop, gameplay hooks |
| `ax.c`, `dsp_hle.inc` | The game's sound mixing, done on the CPU in floating point |
| `plat_win32.c` | Window, OpenGL context, WASAPI sound, fullscreen |
| `input_win32.c` | XInput, DirectInput, keyboard and mouse, remapping, hot-swap |
| `menu.c`, `prompts.c` | The F1 settings screen; button prompts and mouse in the game's menus |
| `online.inc`, `net.c`, `netplay.inc`, `netsim.inc` | Online play: menus, lobby and packets, the match, repeatable simulation |
| `memcard.inc`, `savestate.inc` | Saves (Dolphin's GCI format), save states |
| `gxfifo.c`, `gxthread.c` | The graphics command stream and the thread that decodes it |
| `interp.c` | A small PowerPC interpreter for what the generated code hands back |
| `stubs.c` | Stand-ins for the Linux test build |

## Renderer (`gx/`)

GameCube graphics to OpenGL 3.3: `gx_render.c` (state, vertices, lighting, framebuffer copies, widescreen corrections),
`gx_tex.inc` (textures), `gx_shader.inc` (a shader for each texture-combiner setup), `gx_hle.c` (shortcuts for the game's
own graphics calls), `glq.c` (render thread), `glplat_x11.c` (Linux test window).

## Build

| File | Does |
|---|---|
| `setup_native.ps1` | The player's setup: disc to finished game, in a folder of its own |
| `build_native.py` | Compiles and links `mohf_native.exe`; later runs compile only what changed |
| `build-native.cmd` | Runs `build_native.py` on a game folder |
| `apply_inject.py`, `inject_native.txt` | Puts the host's hooks into copies of the generated C |
| `optimize_chunks.py`, `region_native.py` | Speed rewrites of the generated C |
| `version.txt` | The release's version |
| `build_linux.sh`, `build_linux_step.sh`, `Makefile.chunks` | Headless Linux test build |

**Change `version.txt` for every release.** The setup uses it to see that an installed game is out of date, and players
see it when their versions don't match online.

**Online version check.** Every player compiles their own exe, so two exes of the same release are never identical.
`build_native.py` hashes what goes into the program (the processed game code, the mod and host sources, the compiler
version and the options that can change a result) and puts that id in `build_id.h`. `net.c` compares it when somebody
joins. Folder names, dates, line endings and the speed profile don't count.

**Build options** are environment variables read by `build_native.py`: `MOHF_CONSOLE=1` (an exe with a console window),
`MOHF_PGO=0` (no speed profile), `MOHF_PGO_GEN=1` (record one), `MOHF_LTO=1`, `MOHF_MARCH`, `MOHF_GAME_OPT`.

## Logs

Normal play writes none. `Logs=1` under `[Launcher]` in `launcher.ini`, or `MOHF_LOG=1`, writes:

- `native.log`: the host. A second copy writes `native_2.log`, an online match `native_match.log`.
- `mohf_mouse.log`, `mohf_music.log`, `mohf_trace.log`: the mod code.

Redirecting the program's error output to a file or pipe also turns them on; the host's messages then go there. A fatal
error always shows a message box, and without logs it leaves `mohf_error.txt`.
