# Medal of Honor: Frontline, native PC version

**Medal of Honor: Frontline** (GameCube, USA, 2002) as a native Windows program, built on your PC from your own disc.

The game's own program is statically recompiled: its PowerPC code is translated to C and compiled for x86-64. Around it
is a runtime written for this project, which takes the place of the GameCube: graphics in OpenGL, sound, input, saves
and online play. No emulator is involved. The aim of this version ("Vanilla") is the original game, as close to how it
was made as possible, that runs very well and feels at home on a PC.

No game files are in this repository or its releases. You need your own copy of the game.

- [What you need](#what-you-need) · [Installing](#installing) · [Playing](#playing) · [Online](#online)
- [What is different from the original game](#what-is-different-from-the-original-game)
- [What is different from the repository this was forked from](#what-is-different-from-the-repository-this-was-forked-from)
- [Known issues](#known-issues) · [How it works](#how-it-works) · [Building](#building-from-the-repository) · [Credits and license](#credits-and-license)

## Status

Beta (`native/version.txt`). The menus, missions, saves, split screen and online play work. Two things haven't been
confirmed yet: a full playthrough of the campaign on this version, and an online match between two separate PCs.

## What you need

- Windows 10 or 11, 64-bit, and a graphics card with OpenGL 3.3.
- **Medal of Honor: Frontline for GameCube, USA (GMFE69)**, as an `.iso`, `.gcm` or `.ciso` image, or extracted with
  Dolphin. Convert `.rvz`, `.gcz` and `.nkit` to ISO in Dolphin first. Other regions are refused, because the recompiled
  program and all the fixes are for this exact version.
- About 4 GB of free space, and an internet connection for the first setup (it downloads a portable compiler and Python,
  pinned to exact versions and checked by SHA-256).

## Installing

1. Unpack the release zip into a folder of its own.
2. Start `HonorLauncher.exe`. It opens on **Set up**.
3. Choose your disc and press **START SETUP**. The time left is shown while it works (the text size is on the Launcher page). A fast PC needs a few minutes, a slow laptop up to an hour.
4. Press **DEPLOY** on the Play page.

`Setup.cmd` does the same without the launcher. The game goes to `%LOCALAPPDATA%\MOHF-Native` unless you choose another
folder.

**Updating:** press **Check for updates** in the launcher, then **Get** the new version. The launcher downloads it from this
project's GitHub releases, restarts and rebuilds only what changed in the game. Saves, settings and HQ music are kept. It
looks for updates only when you press the button. (1.0.0-beta2 and older can't do this: unpack the new release into a new
folder and press **UPDATE** on the **Set up** page.)

**Sharing:** share the release zip, never your game folder. The built `mohf_native.exe` contains the game's program, and
`game\` is your disc.

## Playing

Keyboard and mouse, Xbox, PlayStation, Nintendo and other controllers are found by themselves and can be changed while
playing. The button prompts follow the device in use.

| Action | Keyboard and mouse | Xbox controller |
|---|---|---|
| Move / look | W A S D / mouse | Left / right stick |
| Fire / aim | Left / right mouse button | Right / left trigger |
| Action, melee | E, F | A, X |
| Crouch, jump, reload | C, Space, R | B, Y, right bumper |
| Change weapon (D-pad left / right) | Z / X | D-pad |
| Walk | Left Shift | Left stick, gently |
| Pause | Esc | Menu |

These are the defaults; everything can be remapped.

| Key | Does |
|---|---|
| F1 | PC settings: picture, frame rate, sound, controls |
| F5 / F7 | Save / load a save state; F6 picks the slot. Off in online matches |
| Alt+Enter | Fullscreen on or off |

The game's own saves are in `user\GC\USA\Card A` in the game folder, in the same format Dolphin uses.

**HQ music:** if you own the soundtrack, the **HQ music** page of the launcher matches your files to the game's music and
plays them in its place. It needs Python 3 and ffmpeg. See [tools/music](tools/music/README.md).

**Logs** are off. To report a problem, turn on **Write log files** on the launcher's Log page (or put `Logs=1` under
`[Launcher]` in `launcher.ini`), play until it happens, and send `native.log`. If the game has to stop because of an
error, it says why and leaves a short `mohf_error.txt`.

## Online

Choose Multiplayer, then **Online**. One player hosts and gives the others the code; up to four players can join, with
more than one on the same PC if you like.

- The host's UDP port **7777** must be reachable: forward it in the router, or use a VPN such as Tailscale or ZeroTier.
  There is no lobby server yet.
- Everyone needs the **same release** and the same disc. The game checks this when you join and says which versions don't
  match. Everybody compiles their own copy, so the check compares what the game was built from, not the exe files.
- All PCs run the same match in step and exchange only inputs, so a slow connection makes everyone wait.

## What is different from the original game

**Picture**
- Runs at 60, 120, 144, 240 or unlimited frames a second in missions (30 is there too). Menus keep the console's pacing.
- Up to 6 times the original resolution, and real widescreen: the view is wider, not stretched, and the HUD, compass and
  scopes keep their shape. 4:3 is still available.
- Optional field of view. Things are drawn farther away: draw distance is 200% by default, and 100% is the original.
- A fix for hats that vanished from distant soldiers.

**Controls**
- Mouse aim, full remapping, and controllers that can be swapped while playing.
- Menus work with the mouse, and prompts show the keys or buttons you are using.
- The mouse wheel zooms scoped weapons. An optional crosshair is off by default.

**Around the game**
- A PC settings screen (F1), save states, and Exit to Desktop on the main menu.
- The game saves by itself after a mission, so the end-of-mission list (save, replay, War Room) is skipped. It comes back
  when auto-save is off or a save fails.
- The controller layout screen is skipped, and so are the intro movies unless you turn them on.
- Cleaner sound mixing at 48 kHz, and the optional HQ music.

**The game itself.** Enemy fire rates and damage are the original's. These are the only changes:

| Change | Why | Turn it off |
|---|---|---|
| Enemies change between standing, crouching and prone over half a second | They snapped from one to the other. Only the picture changes | `MOHF_CROUCHTIME=0` |
| Gerritt waits for you in Operation Rapunzel | He ran ahead and was gone when you came back | `kit/patch_data.py --revert` |
| Six guns fire in multiplayer at their single-player rates | Multiplayer had its own rates for them | `MOHF_MPFIRE=0` |

Names starting with `MOHF_` are environment variables.

**Multiplayer**
- Split screen for two to four players with any mix of controllers, keyboard and mouse.
- Online play, which the GameCube game never had.

## What is different from the repository this was forked from

This is a fork of [goodshepherd23/MOHFrontline-Recomp](https://github.com/goodshepherd23/MOHFrontline-Recomp), taken at
**v0.2.5**. That project did the groundwork: recompiling this game from the player's disc, the tuned build, the Hor+
widescreen camera and the setup that this one's grew from.

| | Forked version (v0.2.5) | This version |
|---|---|---|
| What runs the game | ModernGekko, a runtime built on Dolphin's hardware emulation, with the game as a DLL | One native program, `mohf_native.exe`, with its own host (`native/host`) |
| Graphics | Dolphin's Direct3D 11, Vulkan or OpenGL | Own GameCube-to-OpenGL renderer (`native/gx`) |
| Sound | Dolphin's DSP emulation | The game's sound mixing done directly on the PC |
| Frame rate | The console's own | Up to 240 or unlimited in missions |
| Widescreen | Wider camera; HUD and menus stretched | Also corrects the HUD, compass, scopes, gun and menus |
| Mouse | Moves the emulated right stick, with its top turning speed | Turns the view directly |
| Controllers | Xbox, mapped in Dolphin's files | Xbox, PlayStation, Nintendo and others, remapped in the game |
| Multiplayer | Not covered | Split screen on any devices, and online |
| Launcher | A settings window | Honor Launcher: setup, settings, HQ music, saves |
| Also new here | | F1 settings, auto-save, device-aware prompts, mouse menus, HQ music, the gameplay fixes above |

**Kept from it:** the DolRecomp recompiler and its patches, `kit/inject.txt` (extended here), the disc tools and the
pinned downloads.

**Newer upstream work:** v0.2.6 to v0.3.1 came out after the fork. Only the Gerritt fix was taken from them, because the
rest is mostly for the Dolphin-based runtime. Upstream's cheats and its support for Proton (Linux) are not here.

The forked version's own files (`launcher/`, `kit/setup.ps1`, `kit/build_module.py`, `tools/package.ps1`, `tzshim/`) are
still in the repository, but releases of this version don't use them.

## Known issues

- **No rumble yet.**
- Above 60 fps, some animation blends run too fast. Enemy stances are fixed; others are not.
- Online hasn't been tried between two separate PCs, and has no lobby server or automatic port forwarding.
- PlayStation and Nintendo controller layouts haven't been checked with real controllers.
- Display scaling and laptops with two graphics chips have no special support. If the game is slow on such a laptop, set
  `mohf_native.exe` to High performance in Windows' graphics settings.
- Two rare GameCube graphics features, indirect textures and z-textures, aren't drawn. No scene seen so far uses them.
- Windows only, and the USA disc only.

## How it works

1. `native/setup_native.ps1` checks the disc, extracts it and applies the data fix (`kit/patch_data.py`).
2. `kit/elf2dol.py` turns the game's real program, `Moh2RelGC.elf`, into the form the recompiler reads.
3. DolRecomp translates it to C, with this project's hooks from `kit/inject.txt`.
4. `native/apply_inject.py` adds the native host's hooks (`native/inject_native.txt`) and speeds up the C.
5. `native/build_native.py` compiles everything with clang into `mohf_native.exe`.

| Folder | Holds |
|---|---|
| `native/host` | Clock, disc, saves, sound, input, settings screen, online play |
| `native/gx` | Renderer |
| `kit/module-src/mod` | Mouse aim, frame rate, HQ music and settings hooks |
| `honor-launcher` | The launcher |
| `tools` | Release packaging, HQ music importer |

More detail: [native/README.md](native/README.md), and the history in
[native/CHANGELOG-native.md](native/CHANGELOG-native.md).

## Building from the repository

- **The game**, in a folder that has been set up: `native\build-native.cmd "<game folder>"`.
- **A release zip:** `tools\package_native.ps1` (its first lines explain the arguments). `dolrecomp.exe` isn't in the
  repository; take it from a release.

## Credits and license

GPL-3.0, see [LICENSE](LICENSE).

- [goodshepherd23/MOHFrontline-Recomp](https://github.com/goodshepherd23/MOHFrontline-Recomp): the project this is a fork of.
- [ExpansionPak/DolRecomp](https://github.com/ExpansionPak/DolRecomp) (commit `1bec355`, with
  `patches/DolRecomp-1bec355.patch`): the recompiler, included in releases as `runtime\dolrecomp.exe`.
- [ExpansionPak/ModernGekko](https://github.com/ExpansionPak/ModernGekko) and
  [RecompCore](https://github.com/ExpansionPak/RecompCore), a Dolphin fork: the CPU support code and module interface in
  `kit/module-src`, and the runtime of the forked version.
- [llvm-mingw](https://github.com/mstorsjo/llvm-mingw) and Python, downloaded by the setup.
- The launcher uses [stb](https://github.com/nothings/stb) and the fonts Inter and JetBrains Mono (SIL Open Font License).

Made with the help of an AI coding assistant. This is a fan project, not affiliated with or endorsed by Electronic Arts
or Nintendo.
