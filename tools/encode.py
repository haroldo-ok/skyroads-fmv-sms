#!/usr/bin/env python3
"""SkyRoads -> Sega Master System FMV encoder.

WHY THIS WORKS
--------------
In SkyRoads the road viewport is a pure function of the track position
    pos = z / 0x2000
(render.c: obj = exp[pos & 7]; baserow = pos >> 3), and the ship is drawn
separately on top. So a level can be pre-rendered offline into a
*position-indexed* frame stream: the Z80 runs the real 16-bit physics and
seeks into that stream. Accelerating plays the video faster, crashing stops
it -- which is what keeps this a game rather than a movie.

VRAM MAP (448 tile slots, the hard SMS limit)
      0.. 59   ship sprite patterns: 5 tilt frames x 12 tiles (32x24)
     60.. 63   spare
     64..447   one private slot per road cell (32x12 window) = 384
Sprites are told to use the FIRST half of tile memory
(SMS_useFirstHalfTilesforSprites) so sprite patterns and road tiles never
collide. Because every cell owns a fixed slot, the tilemap is written ONCE
at level start and never touched again: a frame delta carries only tile
pixels, the cheapest possible per-frame work on a Z80.

STREAM FORMAT (decoded by apply_delta() in main.c)
    per run:  <skip> <count> <count x u16 tile_id>
              skip 255 = "skip 254 and keep going" (long-skip escape)
    end:      skip == 0 && count == 0
"""
import numpy as np
import sys
from collections import Counter

W, H, VIEW_H = 320, 200, 138
WIN_X, WIN_Y, WIN_W, WIN_H = 32, 1, 256, 96
TW, TH = WIN_W // 8, WIN_H // 8          # 32 x 12
NCELLS = TW * TH                         # 384
CELL_TILE0 = 64                          # first VRAM slot used by the road
BANK = 16384

SHIP_W, SHIP_H = 32, 24                  # 4x3 tiles
SHIP_TILES = 12
SHIP_TILTS = [0, 2, 3, 4, 6]             # 5 of the original 7 lean frames
NTILT = len(SHIP_TILTS)


def planar(tile):
    """8x8 nibbles -> 32 bytes, SMS 4-bitplane format."""
    out = bytearray()
    for y in range(8):
        row = tile[y]
        for p in range(4):
            b = 0
            for x in range(8):
                if (row[x] >> p) & 1:
                    b |= 0x80 >> x
            out.append(b)
    return bytes(out)


def nearest(pal, r, g, b, skip0=False):
    r, g, b = int(r), int(g), int(b)
    best, bd = 0, 1 << 30
    for j, s in enumerate(pal):
        if skip0 and j == 0:
            continue
        s = int(s)
        d = (r - (s & 3))**2 + (g - ((s >> 2) & 3))**2 + (b - ((s >> 4) & 3))**2
        if d < bd:
            bd, best = d, j
    return best


def main():
    raw = np.fromfile('data/road1.raw', dtype=np.uint8).reshape(-1, H, W)
    view = raw[:, 32:32 + VIEW_H, :]
    n = view.shape[0]
    vga = np.frombuffer(open('data/road1.raw.pal', 'rb').read(),
                        dtype=np.uint8).reshape(256, 3)
    pr, pg, pb = vga[:, 0] >> 4, vga[:, 1] >> 4, vga[:, 2] >> 4
    sms = pr | (pg << 2) | (pb << 4)

    # ---- BG palette: the 16 SMS colours covering most road pixels --------
    cnt = Counter()
    u, c = np.unique(view, return_counts=True)
    for a, b in zip(u, c):
        cnt[int(sms[a])] += int(b)
    order = [x for x, _ in cnt.most_common(17)]
    bgpal = [0] + [x for x in order if x != 0][:15]   # index 0 = black
    while len(bgpal) < 16:
        bgpal.append(0)
    bglut = np.array([nearest(bgpal, pr[i], pg[i], pb[i]) for i in range(256)],
                     np.uint8)

    # ---- road cells + global tile dictionary -----------------------------
    win = bglut[view[:, WIN_Y:WIN_Y + WIN_H, WIN_X:WIN_X + WIN_W]]
    cells = win.reshape(n, TH, 8, TW, 8).transpose(0, 1, 3, 2, 4)
    cells = np.ascontiguousarray(cells).reshape(n, NCELLS, 64)
    flat = cells.reshape(-1, 64)
    uniq, inv = np.unique(flat, axis=0, return_inverse=True)
    ids = inv.reshape(n, NCELLS).astype(np.uint16)
    ntiles = len(uniq)
    print(f'{n} frames, {NCELLS} cells, {ntiles} tiles '
          f'({ntiles*32/1024:.1f} KB)')
    if ntiles > 65535:
        sys.exit('dictionary too large for u16 ids')

    # ---- per-position deltas + seek snapshots ---------------------------
    # Two separate streams, because they have different jobs:
    #
    #  * DELTAS (played every frame): only the cells that changed since the
    #    previous position. Kept small so the VRAM writes fit in VBlank.
    #    LOSSY: a cell whose new tile differs from the displayed one in
    #    <= THRESH pixels is left alone -- invisible at 2 bits/channel, and
    #    it cuts the tile traffic substantially.
    #
    #  * SNAPSHOTS (only used when seeking with the display off, i.e. at
    #    boot or after a crash): the full 384-cell state every SNAPIVL
    #    positions, as raw u16s. Emitting these OUTSIDE the delta stream is
    #    what keeps gameplay free of 384-tile spikes.
    #
    # The encoder resets its model of the screen to the exact frame at every
    # snapshot point, so deltas that follow a snapshot stay in sync.
    THRESH = 8
    SNAPIVL = 8
    MAXUPD = 22          # hard cap: tiles a single position may upload
    tilepix = uniq
    shown = np.zeros(NCELLS, np.int32) - 1
    frames, upd_counts, snaps = [], [], []
    for f in range(n):
        cur = ids[f]
        if f % SNAPIVL == 0:
            snaps.append(cur.astype('<u2').tobytes())
            shown = cur.astype(np.int32).copy()   # decoder is exact here
            changed = np.array([], np.int64)      # nothing left to send
        else:
            cand = np.flatnonzero(cur != shown)
            if len(cand):
                d = (tilepix[cur[cand]] != tilepix[shown[cand]]).sum(1)
                changed = cand[d > THRESH]
            else:
                changed = cand
            # Hard cap the per-position upload so a delta can never overrun
            # VBlank. When a position changes more than MAXUPD cells we send
            # the most-different ones now; the rest are picked up by the
            # following positions (they stay in `changed` because `shown`
            # only records what we actually sent).
            if len(changed) > MAXUPD:
                d2 = (tilepix[cur[changed]] != tilepix[shown[changed]]).sum(1)
                keep = changed[np.argsort(-d2, kind='stable')[:MAXUPD]]
                changed = np.sort(keep)
            shown[changed] = cur[changed]
        upd_counts.append(len(changed))
        buf = bytearray()
        i, cursor = 0, 0
        while i < len(changed):
            j = i
            while (j + 1 < len(changed) and changed[j + 1] == changed[j] + 1
                   and (j - i + 1) < 255):
                j += 1
            skip = int(changed[i]) - cursor
            while skip >= 255:
                buf += bytes((255, 0))
                skip -= 254
            buf.append(skip)
            buf.append(j - i + 1)
            for k in range(i, j + 1):
                t = int(cur[changed[k]])
                buf += bytes((t & 0xff, t >> 8))
            cursor = int(changed[j]) + 1
            i = j + 1
        buf += bytes((0, 0))
        frames.append(bytes(buf))
    sizes = np.array([len(x) for x in frames])
    uc = np.array(upd_counts)
    print(f'delta bytes: mean {sizes.mean():.0f} max {sizes.max()} '
          f'total {sizes.sum()/1024:.1f} KB')
    print(f'tiles per position: mean {uc.mean():.1f} '
          f'p95 {np.percentile(uc,95):.0f} max {uc.max()}  '
          f'(VBlank fits ~24)')
    print(f'{len(snaps)} snapshots x {NCELLS*2} B = '
          f'{len(snaps)*NCELLS*2/1024:.1f} KB')

    # ---- ship sprites: own palette, index 0 = transparent ----------------
    cars = open('data/road1.raw.cars', 'rb').read()
    nsp = cars[0] | (cars[1] << 8)
    sp = np.frombuffer(cars[2:], dtype=np.uint8).reshape(nsp, 24, 29)
    shipsrc = [sp[14 + 9 * t] for t in SHIP_TILTS]
    scnt = Counter()
    for img in shipsrc:
        for v, k in zip(*np.unique(img, return_counts=True)):
            if v:
                scnt[int(sms[v])] += int(k)
    sppal = [0] + [x for x, _ in scnt.most_common(15)]
    while len(sppal) < 16:
        sppal.append(0)
    splut = np.array([nearest(sppal, pr[i], pg[i], pb[i], skip0=True)
                      for i in range(256)], np.uint8)

    blank = planar(np.zeros((8, 8), np.uint8))
    ship_tiles = bytearray()
    for img in shipsrc:
        canvas = np.zeros((SHIP_H, SHIP_W), np.uint8)      # 24 x 32
        q = splut[img]
        q[img == 0] = 0                                     # keep transparency
        canvas[:, 1:1 + 29] = q
        for ty in range(3):
            for tx in range(4):
                ship_tiles += planar(canvas[ty*8:ty*8+8, tx*8:tx*8+8])
    assert len(ship_tiles) == NTILT * SHIP_TILES * 32
    print(f'ship: {NTILT} tilts x {SHIP_TILES} tiles = {len(ship_tiles)} B')

    # explosion: 14 frames, uploaded on demand into the ship's tile slots
    NEXPL = 14
    expl_tiles = bytearray()
    for e in range(NEXPL):
        canvas = np.zeros((SHIP_H, SHIP_W), np.uint8)
        img = sp[e]
        q = splut[img]
        q[img == 0] = 0
        canvas[:, 1:1 + 29] = q
        for ty in range(3):
            for tx in range(4):
                expl_tiles += planar(canvas[ty*8:ty*8+8, tx*8:tx*8+8])
    print(f'explosion: {NEXPL} frames x {SHIP_TILES} tiles = '
          f'{len(expl_tiles)} B')

    # ---- pack data into 16 KiB banks -------------------------------------
    tiledata = b''.join(planar(t.reshape(8, 8)) for t in uniq)
    banks = []
    for i in range(0, ntiles, 512):                 # 512 tiles == one bank
        banks.append(bytearray(tiledata[i*32:(i+512)*32]))
    n_tile_banks = len(banks)

    snap_loc = []
    for sn in snaps:
        if not banks or len(banks[-1]) + len(sn) > BANK:
            banks.append(bytearray())
        snap_loc.append((len(banks) - 1, len(banks[-1])))
        banks[-1] += sn

    frame_loc = []
    for fr in frames:
        if not banks or len(banks[-1]) + len(fr) > BANK:
            banks.append(bytearray())
        frame_loc.append((len(banks) - 1, len(banks[-1])))
        banks[-1] += fr
    nbanks = len(banks)
    print(f'tiles in data banks 0..{n_tile_banks-1}, '
          f'frames in {frame_loc[0][0]}..{frame_loc[-1][0]}, '
          f'{nbanks} data banks')

    with open('gen/bank_data.bin', 'wb') as fh:
        for b in banks:
            fh.write(bytes(b) + b'\0' * (BANK - len(b)))

    # ---- physics lookup tables (replace Z80-hostile divisions) -----------
    # sr_tile_at: col = x/0x80 - 0x5f, then col/0x2e picks the road column
    coltab = [min(6, cc // 0x2e) for cc in range(0x142)]
    # sr_solid / sr_in_tunnel: t = 0x17 - ((x/0x80 - 0x31) % 0x2e), where %
    # is C's truncating remainder (can be negative). Store t + 128 so the
    # table stays an unsigned byte; main.c subtracts the bias.
    ttab = []
    for v in range(512):
        m = int(np.fix((v - 0x31) / 0x2e))
        t = 0x17 - ((v - 0x31) - m * 0x2e)
        assert -128 <= t <= 127, t
        ttab.append(t + 128)

    grid = open('data/road1.raw.grid', 'rb').read()
    gravity, word2, word3, rows = (grid[0] | (grid[1] << 8),
                                   grid[2] | (grid[3] << 8),
                                   grid[4] | (grid[5] << 8),
                                   grid[6] | (grid[7] << 8))
    roadcells = np.frombuffer(grid[8:], dtype='<u2')

    rowgeom = [1 if (roadcells.reshape(rows, 7)[r] & 0x0f00).any() else 0
               for r in range(rows)]
    print(f'rows with block geometry: {sum(rowgeom)} of {rows}')

    def carr(name, data, typ='unsigned char', per=16, fmt='0x%02x'):
        s = [f'const {typ} {name}[] = {{']
        for i in range(0, len(data), per):
            s.append('  ' + ','.join(fmt % v for v in data[i:i+per]) + ',')
        return '\n'.join(s + ['};'])

    with open('gen/video_data.h', 'w') as fh:
        fh.write('/* generated by tools/encode.py -- do not edit */\n'
                 '#ifndef VIDEO_DATA_H\n#define VIDEO_DATA_H\n\n')
        for k, v in [('VID_FRAMES', n), ('VID_CELLS', NCELLS),
                     ('VID_TW', TW), ('VID_TH', TH), ('VID_NTILES', ntiles),
                     ('CELL_TILE0', CELL_TILE0), ('SHIP_TILES', SHIP_TILES),
                     ('SHIP_NTILT', NTILT), ('DATA_BANK0', 2),
                     ('ROAD_ROWS', rows), ('ROAD_GRAVITY', gravity),
                     ('ROAD_WORD2', word2), ('ROAD_WORD3', word3),
                     ('WIN_TILE_Y', 2), ('SNAPIVL', 8),
                     ('NSNAPS', len(snaps)),
                     ('FUEL_Q', 0x7530 // word2),
                     ('OXY_DRAIN', 0x7530 // (0x24 * word3)),
                     ('WIN_X', WIN_X), ('WIN_Y', WIN_Y),
                     ('BLANK_TILE', 60), ('NEXPL', 14)]:
            fh.write(f'#define {k:14s} {v}\n')
        fh.write('\nextern const unsigned char bg_palette[16];\n'
                 'extern const unsigned char sprite_palette[16];\n'
                 'extern const unsigned char ship_tiles[];\n'
                 'extern const unsigned char blank_tile[32];\n'
                 'extern const unsigned char tilt_map[7];\n'
                 'extern const signed char   pan_tab[7];\n'
                 'extern const unsigned char expl_tiles[];\n'
                 'extern const unsigned int  road_cells[];\n'
                 'extern const unsigned char col_tab[];\n'
                 'extern const unsigned char row_geom[ROAD_ROWS];\n'
                 'extern const unsigned char t_tab[];\n'
                 'extern const unsigned char frame_bank[VID_FRAMES];\n'
                 'extern const unsigned int  frame_ofs[VID_FRAMES];\n'
                 'extern const unsigned char snap_bank[NSNAPS];\n'
                 'extern const unsigned int  snap_ofs[NSNAPS];\n'
                 '\n#endif\n')

    with open('gen/video_data.c', 'w') as fh:
        fh.write('/* generated by tools/encode.py -- do not edit */\n'
                 '#include "video_data.h"\n\n')
        fh.write(carr('bg_palette', bgpal) + '\n\n')
        fh.write(carr('sprite_palette', sppal) + '\n\n')
        fh.write(carr('ship_tiles', ship_tiles) + '\n\n')
        fh.write(carr('blank_tile', blank) + '\n\n')
        fh.write(carr('expl_tiles', expl_tiles) + '\n\n')
        # physics tilt 0..6 -> which of our SHIP_TILTS frames to show
        tmap = [min(range(NTILT), key=lambda k: abs(SHIP_TILTS[k] - t))
                for t in range(7)]
        fh.write(carr('tilt_map', tmap) + '\n\n')
        # ds:0x38 sprite lean nudge, applied in screen pixels
        fh.write(carr('pan_tab', [-1, -1, -1, 0, 1, 2, 4],
                      'signed char', 8, '%d') + '\n\n')
        fh.write(carr('road_cells', roadcells, 'unsigned int', 12, '0x%04x')
                 + '\n\n')
        fh.write(carr('col_tab', coltab) + '\n\n')
        fh.write(carr('row_geom', rowgeom) + '\n\n')
        fh.write(carr('t_tab', ttab) + '\n\n')
        fh.write(carr('frame_bank', [b + 2 for b, _ in frame_loc]) + '\n\n')
        fh.write(carr('frame_ofs', [0x8000 + o for _, o in frame_loc],
                      'unsigned int', 12, '0x%04x') + '\n\n')
        fh.write(carr('snap_bank', [b + 2 for b, _ in snap_loc]) + '\n\n')
        fh.write(carr('snap_ofs', [0x8000 + o for _, o in snap_loc],
                      'unsigned int', 12, '0x%04x') + '\n')

    print(f'ROM: 2 code banks + {nbanks} data banks = {(nbanks+2)*16} KB')
    with open('data/video_meta.txt', 'w') as fh:
        fh.write(f'frames {n}\ntiles {ntiles}\nbanks {nbanks}\n'
                 f'maxdelta {int(sizes.max())}\n')


if __name__ == '__main__':
    main()
