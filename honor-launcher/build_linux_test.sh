#!/bin/sh
# Headless test build: renders every page to PNG.  usage: ./build_linux_test.sh <game install folder> [out dir]
set -e
cd "$(dirname "$0")"
gcc -O2 -std=gnu11 -Wno-format-truncation -o hl_test src/gfx.c src/ini.c src/games.c src/frontline.c src/ui.c src/plat_headless.c -lm
mkdir -p test_run/fonts "${2:-test_shots}"
cp fonts/*.ttf test_run/fonts/
./hl_test test_run test_run/data "${2:-test_shots}" "$1"
