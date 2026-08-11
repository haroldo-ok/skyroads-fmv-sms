#!/usr/bin/env bash
# Download the freeware SkyRoads data files into gamedata/.
#
# This project does NOT redistribute Bluemoon Interactive's files (same policy
# as the upstream skyroads-32x repo). SkyRoads was released as freeware and its
# readme.txt grants reverse engineering and modification; the retail archive is
# still mirrored by the usual DOS game sites.
#
# Only these are actually needed to regenerate the video:
#   ROADS.LZS  TREKDAT.LZS  WORLD0.LZS  CARS.LZS  DASHBRD.LZS
#   MAINMENU.LZS SETMENU.LZS HELPMENU.LZS GOMENU.LZS INTRO.LZS
#   ANIM.LZS FUL_DISP.DAT OXY_DISP.DAT SPEED.DAT INTRO.SND DEMO.REC
set -euo pipefail

DEST="${1:-gamedata}"
URL="${SKYROADS_URL:-https://www.dosgames.com/files/skyroads.zip}"

mkdir -p "$DEST"
if [ -f "$DEST/ROADS.LZS" ]; then
  echo ">> $DEST already populated - nothing to do"
  exit 0
fi

TMP="$(mktemp -d)"
trap 'rm -rf "$TMP"' EXIT

echo ">> downloading $URL"
curl -fsSL -A "Mozilla/5.0" -e "https://www.dosgames.com/game/skyroads/" \
     -o "$TMP/skyroads.zip" "$URL"

echo ">> extracting"
unzip -oq "$TMP/skyroads.zip" -d "$DEST"

if [ ! -f "$DEST/ROADS.LZS" ]; then
  echo "!! ROADS.LZS missing - the archive layout may have changed" >&2
  exit 1
fi

echo ">> ok:"
ls -1 "$DEST" | head -30
echo
echo "Now regenerate the video and build:"
echo "  gcc -O2 -w -o build/dump_road tools/dump_road.c ../skyroads-32x/src/core/{assets,render,play,gfx,lzs,tables}.c"
echo "  ./build/dump_road $DEST 1 data/road1.raw"
echo "  python3 tools/encode.py && make"
