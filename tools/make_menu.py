#!/usr/bin/env python3
"""Build the title screen and menu font as SMS tile data.

Two assets come out of here:

  * a full 32x24 title screen (art + tilemap + 16-colour palette), drawn here
    with PIL from the game's own ship sprite plus a hand-built logo, then
    deduplicated into unique 8x8 tiles;
  * a 4-colour 8x8 font covering ' ' .. 'Z' plus a cursor glyph, used by the
    title screen's prompt line and by the level-select grid.

Tile budget: the road video owns pattern slots 64..447, and it reloads them
whenever a level starts, so the title screen is free to borrow the same range
while no level is running. The font is parked at 448..511, above everything
the road uses, so it survives a level load and the menus can always draw.

Usage: make_menu.py <gamedata_dir> <out_dir>
"""
from __future__ import annotations

import struct
import sys
from pathlib import Path

import numpy as np
from PIL import Image, ImageDraw

sys.path.insert(0, str(Path(__file__).resolve().parent))
from lzs import Stream, decompress            # noqa: E402

W, H = 256, 192
TW, TH = W // 8, H // 8                       # 32 x 24
CELL_TILE0 = 64                               # first slot the road uses
# VRAM is 16 KiB: patterns 0..447 (448*32 = 0x3800) and then the tilemap at
# 0x3800 and the SAT at 0x3F00. There is therefore NO pattern space above
# 447 -- the font has to share the road's range, which is safe because
# start_level() reloads every road tile it uses. It is placed immediately
# after the title's tiles and both are gone once a level starts.

# 5x7 glyphs for ' '..'Z'. One byte per row, bit 4 = leftmost pixel.
FONT5x7 = {
    ' ': (0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00),
    '!': (0x04, 0x04, 0x04, 0x04, 0x04, 0x00, 0x04),
    '-': (0x00, 0x00, 0x00, 0x1F, 0x00, 0x00, 0x00),
    '.': (0x00, 0x00, 0x00, 0x00, 0x00, 0x0C, 0x0C),
    ':': (0x00, 0x0C, 0x0C, 0x00, 0x0C, 0x0C, 0x00),
    '0': (0x0E, 0x11, 0x13, 0x15, 0x19, 0x11, 0x0E),
    '1': (0x04, 0x0C, 0x04, 0x04, 0x04, 0x04, 0x0E),
    '2': (0x0E, 0x11, 0x01, 0x02, 0x04, 0x08, 0x1F),
    '3': (0x1F, 0x02, 0x04, 0x02, 0x01, 0x11, 0x0E),
    '4': (0x02, 0x06, 0x0A, 0x12, 0x1F, 0x02, 0x02),
    '5': (0x1F, 0x10, 0x1E, 0x01, 0x01, 0x11, 0x0E),
    '6': (0x06, 0x08, 0x10, 0x1E, 0x11, 0x11, 0x0E),
    '7': (0x1F, 0x01, 0x02, 0x04, 0x08, 0x08, 0x08),
    '8': (0x0E, 0x11, 0x11, 0x0E, 0x11, 0x11, 0x0E),
    '9': (0x0E, 0x11, 0x11, 0x0F, 0x01, 0x02, 0x0C),
    'A': (0x0E, 0x11, 0x11, 0x1F, 0x11, 0x11, 0x11),
    'B': (0x1E, 0x11, 0x11, 0x1E, 0x11, 0x11, 0x1E),
    'C': (0x0E, 0x11, 0x10, 0x10, 0x10, 0x11, 0x0E),
    'D': (0x1C, 0x12, 0x11, 0x11, 0x11, 0x12, 0x1C),
    'E': (0x1F, 0x10, 0x10, 0x1E, 0x10, 0x10, 0x1F),
    'F': (0x1F, 0x10, 0x10, 0x1E, 0x10, 0x10, 0x10),
    'G': (0x0E, 0x11, 0x10, 0x17, 0x11, 0x11, 0x0F),
    'H': (0x11, 0x11, 0x11, 0x1F, 0x11, 0x11, 0x11),
    'I': (0x0E, 0x04, 0x04, 0x04, 0x04, 0x04, 0x0E),
    'J': (0x07, 0x02, 0x02, 0x02, 0x02, 0x12, 0x0C),
    'K': (0x11, 0x12, 0x14, 0x18, 0x14, 0x12, 0x11),
    'L': (0x10, 0x10, 0x10, 0x10, 0x10, 0x10, 0x1F),
    'M': (0x11, 0x1B, 0x15, 0x15, 0x11, 0x11, 0x11),
    'N': (0x11, 0x19, 0x15, 0x13, 0x11, 0x11, 0x11),
    'O': (0x0E, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0E),
    'P': (0x1E, 0x11, 0x11, 0x1E, 0x10, 0x10, 0x10),
    'Q': (0x0E, 0x11, 0x11, 0x11, 0x15, 0x12, 0x0D),
    'R': (0x1E, 0x11, 0x11, 0x1E, 0x14, 0x12, 0x11),
    'S': (0x0F, 0x10, 0x10, 0x0E, 0x01, 0x01, 0x1E),
    'T': (0x1F, 0x04, 0x04, 0x04, 0x04, 0x04, 0x04),
    'U': (0x11, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0E),
    'V': (0x11, 0x11, 0x11, 0x11, 0x11, 0x0A, 0x04),
    'W': (0x11, 0x11, 0x11, 0x15, 0x15, 0x15, 0x0A),
    'X': (0x11, 0x11, 0x0A, 0x04, 0x0A, 0x11, 0x11),
    'Y': (0x11, 0x11, 0x0A, 0x04, 0x04, 0x04, 0x04),
    'Z': (0x1F, 0x01, 0x02, 0x04, 0x08, 0x10, 0x1F),
}
FONT_CHARS = " !-.:0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ"


def planar(tile: np.ndarray) -> bytes:
    """8x8 array of 0..15 -> SMS 4bpp planar, 32 bytes."""
    out = bytearray()
    for y in range(8):
        row = tile[y]
        for bit in range(4):
            byte = 0
            for x in range(8):
                if (int(row[x]) >> bit) & 1:
                    byte |= 0x80 >> x
            out.append(byte)
    return bytes(out)


def sms_rgb(c) -> int:
    """6-bit VGA triple -> SMS 2-bit-per-channel palette byte."""
    r, g, b = (int(v) >> 4 for v in c)
    return (b << 4) | (g << 2) | r


def load_ship(gamedata: Path):
    """Neutral ship sprite (index 14) plus the game palette.

    tools/dump_road2.c already decoded CARS.LZS and the 256-entry VGA palette
    into data/road1.raw.{cars,pal}, so reuse those rather than re-implementing
    the LZS container here.
    """
    base = Path(__file__).resolve().parent.parent / "data"
    cars = (base / "road1.raw.cars").read_bytes()
    nsp = cars[0] | (cars[1] << 8)
    sp = np.frombuffer(cars[2:2 + nsp * 24 * 29],
                       dtype=np.uint8).reshape(nsp, 24, 29)
    pal = np.frombuffer((base / "road1.raw.pal").read_bytes(),
                        dtype=np.uint8).reshape(256, 3)
    return sp[14], pal


def build_title(gamedata: Path):
    """Compose the 256x192 title screen directly in a fixed 16-colour palette.

    Adaptive quantisation wasted entries on gradient banding, so instead the
    palette is chosen up front from the SMS's 2-bit-per-channel space and the
    art is drawn straight into palette indices. Everything is authored to
    land exactly on one of these 16 colours, so nothing has to be re-mapped.
    """
    # index: (r, g, b) each 0..3 in SMS space
    PAL = [
        (0, 0, 0),      # 0  black / letterbox
        (3, 3, 3),      # 1  white
        (2, 2, 2),      # 2  light grey  (road near)
        (1, 1, 1),      # 3  dark grey   (road far)
        (3, 3, 0),      # 4  logo yellow
        (3, 2, 0),      # 5  logo orange
        (3, 0, 0),      # 6  red (lane edge)
        (0, 0, 1),      # 7  deep space blue
        (1, 0, 2),      # 8  horizon violet
        (2, 0, 3),      # 9  horizon magenta
        (0, 1, 2),      # 10 ship mid blue
        (1, 2, 3),      # 11 ship light blue
        (0, 0, 2),      # 12 ship dark blue
        (2, 2, 3),      # 13 pale sky
        (0, 2, 2),      # 14 cyan accent
        (3, 1, 1),      # 15 warm red
    ]
    idx = np.zeros((H, W), np.uint8)

    # --- sky ------------------------------------------------------------
    idx[:112, :] = 0
    rng = np.random.default_rng(7)
    for _ in range(120):
        x = int(rng.integers(0, W))
        y = int(rng.integers(0, 108))
        idx[y, x] = 1 if rng.random() < 0.35 else 13

    # --- ground: two wide bands, no gradient to band ---------------------
    idx[112:150, :] = 7
    idx[150:, :] = 8

    # --- receding road ---------------------------------------------------
    for i in range(80):
        y = 112 + i
        if y >= H:
            break
        t = i / 79.0
        half = int(6 + 122 * t)
        x0 = max(0, 128 - half)
        x1 = min(W, 128 + half)
        idx[y, x0:x1] = 3 if t < 0.45 else 2
        # lane edges
        if x0 > 0:
            idx[y, x0] = 6
        if x1 < W:
            idx[y, x1 - 1] = 6
    # centre dashes
    for i in range(6, 80, 12):
        y = 112 + i
        if y + 3 >= H:
            break
        t = i / 79.0
        w = max(1, int(1 + 4 * t))
        idx[y:y + max(1, int(2 + 3 * t)), 128 - w:128 + w] = 1

    # --- logo -------------------------------------------------------------
    text = "SKYROADS"
    scale = 5
    gw = 6 * scale
    total = len(text) * gw
    ox = (W - total) // 2
    oy = 24
    for gi, ch in enumerate(text):
        rows = FONT5x7[ch]
        for ry, bits in enumerate(rows):
            for rx in range(5):
                if not ((bits >> (4 - rx)) & 1):
                    continue
                x0 = ox + gi * gw + rx * scale
                y0 = oy + ry * scale
                col = 4 if ry < 4 else 5
                idx[y0:y0 + scale, x0:x0 + scale] = col
                # drop shadow to lift it off the star field
                ys, xs = y0 + scale, x0 + scale
                if ys + 2 < H and xs + 2 < W:
                    sl = idx[ys:ys + 2, x0 + 2:xs + 2]
                    sl[sl == 0] = 15
    d0 = oy + 7 * scale + 4
    idx[d0:d0 + 2, ox:ox + total] = 4

    # --- prompt band ------------------------------------------------------
    # The "PRESS BUTTON" line is drawn with the font, whose colour-0 pixels
    # show whatever tile art is underneath. Flatten rows 176..191 to black so
    # the text always reads cleanly.
    idx[176:192, :] = 0

    # --- the real ship sprite --------------------------------------------
    ship, game_pal = load_ship(gamedata)
    ship_img = np.array(ship)
    rgbpal = np.clip(game_pal.astype(np.int32) * 3 // 63, 0, 3)
    # map each used sprite colour onto the nearest palette entry above
    parr = np.array(PAL, np.int32)
    lut = np.zeros(256, np.uint8)
    for v in range(256):
        c = rgbpal[v]
        lut[v] = int(np.argmin(((parr - c) ** 2).sum(1)))
    sx, sy = (W - 29 * 2) // 2, 126
    for yy in range(24):
        for xx in range(29):
            v = int(ship_img[yy, xx])
            if not v:
                continue
            c = lut[v]
            y0, x0 = sy + yy * 2, sx + xx * 2
            if y0 + 1 < H and x0 + 1 < W:
                idx[y0:y0 + 2, x0:x0 + 2] = c

    palette = [(b << 4) | (g << 2) | r for (r, g, b) in PAL]
    return idx, palette


def dedupe(idx: np.ndarray, budget: int):
    """Split into 8x8 tiles and deduplicate; returns (tiles, tilemap)."""
    cells = idx.reshape(TH, 8, TW, 8).transpose(0, 2, 1, 3).reshape(-1, 8, 8)
    flat = cells.reshape(-1, 64)
    uniq, inv = np.unique(flat, axis=0, return_inverse=True)
    if len(uniq) > budget:
        # merge the least-used tiles into their nearest survivors
        counts = np.bincount(inv, minlength=len(uniq))
        keep = np.argsort(-counts)[:budget]
        keepset = uniq[keep]
        remap = np.zeros(len(uniq), np.int32)
        for i in range(len(uniq)):
            if i in set(keep.tolist()):
                remap[i] = int(np.where(keep == i)[0][0])
            else:
                remap[i] = int(np.argmin(
                    ((keepset.astype(int) - uniq[i].astype(int)) ** 2).sum(1)))
        inv = remap[inv]
        uniq = keepset
    return uniq.reshape(-1, 8, 8), inv.reshape(TH, TW)


def build_font():
    """4-colour font tiles: colour 1 = glyph, 0 = transparent/background."""
    tiles = []
    for ch in FONT_CHARS:
        rows = FONT5x7[ch]
        t = np.zeros((8, 8), np.uint8)
        for y, bits in enumerate(rows):
            for x in range(5):
                if (bits >> (4 - x)) & 1:
                    t[y + 1, x + 1] = 1
        tiles.append(t)
    # cursor glyph (filled arrow) appended after the printable set
    cur = np.zeros((8, 8), np.uint8)
    for y in range(7):
        w = min(y, 6 - y) + 1
        for x in range(w):
            cur[y + 1, x + 1] = 2
    tiles.append(cur)
    return tiles


def main() -> int:
    gamedata = Path(sys.argv[1])
    outdir = Path(sys.argv[2])
    outdir.mkdir(parents=True, exist_ok=True)

    font = build_font()
    idx, palette = build_title(gamedata)
    # leave room for the font at the top of the shared range
    budget = 448 - CELL_TILE0 - len(font)
    tiles, tmap = dedupe(idx, budget)
    font_tile0 = CELL_TILE0 + len(tiles)

    tdata = b"".join(planar(t) for t in tiles)
    fdata = b"".join(planar(t) for t in font)

    with open(outdir / "menu_data.h", "w") as f:
        f.write("/* generated by tools/make_menu.py -- do not edit */\n")
        f.write("#ifndef MENU_DATA_H\n#define MENU_DATA_H\n\n")
        f.write(f"#define TITLE_NTILES   {len(tiles)}\n")
        f.write(f"#define TITLE_TILE0    {CELL_TILE0}\n")
        f.write(f"#define FONT_TILE0     {font_tile0}\n")
        f.write(f"#define FONT_NTILES    {len(font)}\n")
        f.write(f"#define FONT_CURSOR    {len(font) - 1}\n")
        f.write(f'#define FONT_CHARS     "{FONT_CHARS}"\n')
        f.write(f"#define MENU_TW        {TW}\n#define MENU_TH        {TH}\n\n")
        f.write("extern const unsigned char title_tiles[];\n")
        f.write("extern const unsigned char font_tiles[];\n")
        f.write("extern const unsigned int  title_map[];\n")
        f.write("extern const unsigned char menu_palette[16];\n")
        f.write("\n#endif\n")

    def carr(name, data, typ="unsigned char", per=16, fmt="0x%02x"):
        s = [f"const {typ} {name}[] = {{\n"]
        for i in range(0, len(data), per):
            s.append("    " + ", ".join(fmt % v for v in data[i:i + per]) + ",\n")
        s.append("};\n\n")
        return "".join(s)

    with open(outdir / "menu_data.c", "w") as f:
        f.write("/* generated by tools/make_menu.py -- do not edit */\n")
        f.write('#include "menu_data.h"\n\n')
        f.write(carr("title_tiles", tdata))
        f.write(carr("font_tiles", fdata))
        f.write(carr("title_map", [int(v) + CELL_TILE0 for v in tmap.ravel()],
                     "unsigned int", 12, "0x%04x"))
        # SMS_loadBGPalette() reads 16 raw BYTES; emitting unsigned int would
        # feed the VDP the zero high byte of every entry.
        f.write(carr("menu_palette", palette, "unsigned char", 8, "0x%02x"))

    prev = np.zeros((H, W, 3), np.uint8)
    for i, p in enumerate(palette):
        rgbv = ((p & 3) * 85, ((p >> 2) & 3) * 85, ((p >> 4) & 3) * 85)
        prev[idx == i] = rgbv
    Image.fromarray(prev).save(outdir.parent / "shots" / "title_preview.png")
    print(f"title: {len(tiles)} tiles at {CELL_TILE0}..{font_tile0-1} "
          f"(budget {budget}), font: {len(font)} tiles at "
          f"{font_tile0}..{font_tile0+len(font)-1} (ceiling 447), "
          f"{len(tdata)+len(fdata)} B of patterns")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
