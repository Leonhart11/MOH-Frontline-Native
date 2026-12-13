# Honor Launcher

A launcher for the native PC versions of Medal of Honor games. Frontline is the first game; Rising Sun and
European Assault have slots ready for when native builds exist.

- Plain C, no .NET or browser. The UI is drawn in software (`src/gfx.c`) and shown in a Win32 window
  (`src/plat_win32.c`). Fonts: Inter and JetBrains Mono (SIL Open Font License, see `fonts/`).
- **No game art ships with it.** Its own look (the map, dossier and emblem) is drawn in code. When a game's
  folder is set, the launcher pulls that game's menu art (logo, menu background, briefing photos) from the
  player's own game files into `hldata\art\<game>\` (`src/frontline.c`).
- Settings pages write the same `launcher.ini` keys the game reads at start (`native/host/main.c`).
- HQ music page runs the repo's `tools\music\import_hq.cmd "<game folder>\game" "<soundtrack>" "<game folder>\hqmusic"`
  and shows its progress lines. It looks for the script beside the launcher, one or two folders up, or in the game
  folder; `Importer=<path>` under the game's section in `hldata\honor.ini` overrides that.

## Files next to the exe

    HonorLauncher.exe
    fonts\*.ttf
    hldata\honor.ini        launcher settings: each game's folder, last game, soundtrack folder
    hldata\art\<game>\      art taken from your own game files

## Building

- Windows: `build.cmd` (uses the kit's llvm-mingw by default) -> `dist\`.
- Linux test: `./build_linux_test.sh <folder with mohf_native.exe and game\>` renders every page to `test_shots\`.

## Adding a game

Add an entry to `g_games[]` in `src/games.c`: title, theme colours, and three hooks: `find_install` (does a
folder hold the game?), `extract_art` (write `bg.png`, `logo.png`, `tile.png`, `shot0..5.png` and `shots.ini`),
and the exe/settings file names. Set `playable` to 1.
