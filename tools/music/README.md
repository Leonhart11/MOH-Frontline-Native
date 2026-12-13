# HQ music importer

The game streams its music at reduced quality. The HQ music feature (`kit/module-src/mod/mohf_music.c`, also used by
the native build) swaps in the official soundtrack, sample-aligned, while the game plays.

**No soundtrack audio is in this repository or in releases.** You supply your own copy (rip the CD you own or buy the
album), and `import_hq.py` builds the HQ set from it on your own machine. It never downloads anything.

## What you need

- The extracted game (the folder with `files\DATA`, or `DATA` itself).
- Your soundtrack files in one folder, any format ffmpeg reads (FLAC, WAV, MP3, OGG, M4A, ...). File names don't
  matter: tracks are matched by their audio. If a song is there twice (say an MP3 and a FLAC, named "U4902.mp3" and
  "03 - U-4902.flac"), the best copy is used: lossless first, then the bigger file. Subfolders are ignored unless you pass `--recursive`.
- Python 3.8+ with numpy, and ffmpeg. On Windows:
  `winget install Python.Python.3.12` and `winget install Gyan.FFmpeg` (open a new terminal afterwards).
  `import_hq.cmd` installs numpy for you if it's missing. You can also put `ffmpeg.exe` beside the script.

## Run it

Windows:

    tools\music\import_hq.cmd "<game folder>" "<soundtrack folder>" "<release>\runtime\hqmusic"

Any OS:

    python tools/music/import_hq.py --game <game folder> --soundtrack <soundtrack folder> --out <release>/runtime/hqmusic

Where to put the output: the Dolphin kit reads `runtime\hqmusic` in the release folder. The native build reads
`hqmusic\` beside its build folder first, then the release's `runtime\hqmusic`.

The full soundtrack takes several minutes (about 5 on a recent PC). It is resumable: `--budget <seconds>` stops after
that long, and running the same command again picks up where it left off. Work files (about 800 MB of decoded audio)
go in `<out>.work`; delete that folder when it finishes.

Options: `--work <folder>` (cache location), `--ffmpeg <path>`, `--recursive`, `--force` (redo the matching).

Exit codes: 0 done, 2 bad arguments or missing Python/numpy/ffmpeg, 3 unfinished (budget reached, run again),
4 nothing in the soundtrack matched. Progress lines start with `[scan] [decode] [ost] [match] [build] [done]`, so a
launcher can call the script and show its progress.

## What it does

1. Decodes every music stream in `DATA/*/*/main.mus` and `DATA/SHELL/*.asf` (EA-XA; bit-exact with the old C decoder).
2. Finds each piece in your soundtrack: five 3-second probes per piece, correlated against every track at 4 kHz.
3. Lines the track up with the piece to the sample at the stream's rate (22050 Hz; the main menu's is 48000 Hz),
   one 1 s window at a time, so a piece made of several stretches of a track is followed too; matches its loudness,
   and keeps the game's own audio (with 20 ms crossfades) only where the soundtrack doesn't have that part.
4. Writes `<piece>.pcm` (16-bit stereo, 22050 Hz, same length as the game's piece), `<piece>.p32` (the same at 32000 Hz:
   the native build plays it in place of the game's own straight-line 22->32 kHz conversion, which dulls the treble), `index.bin` (block fingerprints
   for the game to recognise the music as it decodes it) and `report.txt` (track, alignment, gain, coverage per piece).

Pieces from tracks you don't have keep the game's own music. Turn HQ music off with `HQMusic=0` under `[Launcher]` in
launcher.ini (or `MOHF_HQMUSIC=0`); with logs on (`Logs=1`), `mohf_music.log` lists the pieces it played.

`legacy/` holds the earlier multi-step scripts this replaces (kept for reference).
