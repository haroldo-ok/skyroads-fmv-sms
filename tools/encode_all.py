#!/usr/bin/env python3
"""SkyRoads -> SMS multi-level encoder (4 MB cartridge).

WHAT CHANGED vs tools/encode.py (single level, 512 KB)
------------------------------------------------------
1. NO STATIC BACKGROUND. dump_road2 classifies every window pixel as
   "road" or "backdrop" exactly (it renders each frame twice over two
   different pristine fills; road pixels are the ones that agree). The
   backdrop becomes colour code 0 -- a flat sky. That removes the most
   detailed, most tile-hungry part of the picture, which was over half
   the window and produced thousands of one-off tiles.

2. ONE GLOBAL DICTIONARY for all 30 levels. Road pixels come from the
   constant sr_quad[] fill table, so per level we rank the road palette
   indices by frequency and renumber them 1..15. Structurally identical
   geometry then yields byte-identical tiles in every level, and only the
   16-entry CRAM differs. Levels 2..30 reuse a large part of the tiles
   level 1 already paid for.

3. HALF-MIRROR FOLDING. The road is left/right symmetric, so cells in the
   left half of the screen are mirrored before dictionary lookup and the
   tilemap's per-cell H-flip bit undoes it in hardware. Free ~20%.

4. NEAR-DUPLICATE MERGING (VQ). A new tile within VQTOL differing pixels
   of one already in the dictionary reuses it instead. LSH buckets on a
   4x4 downsample keep the search fast.

5. ONLY REFERENCED TILES ARE STORED. The old encoder shipped every unique
   tile in the level; the lossy delta filter means less than half are ever
   uploaded. Storing just the referenced ones was a >50% cut on its own.

6. NO SNAPSHOT STREAM, NO frame_ofs TABLE. Speed is never negative, so
   playback is strictly forward: the decoder keeps a running (bank,
   offset) cursor and each delta is self-terminating. A restart rewinds to
   the level's start pointer. That deletes 41 KB/level of snapshots and
   ~100 KB of index tables.

Stream format per position (unchanged decoder shape):
    <skip> <count> <count x u16 tile_id LE>   ... <0> <0> = end
    skip 255,count 0 = skip 254 and continue
A delta never straddles a bank: the packer skips to the next bank when
fewer than MAXDELTA bytes remain, and the decoder applies the same rule.
"""
import numpy as np
import subprocess, os, sys, struct

H, W = 96, 256
TW, TH = 32, 12
NCELLS = TW * TH                 # 384
BANK = 16384
MINDIFF = 1                      # ignore cell changes smaller than this
MAXUPD = 64                      # steady-state cap on tiles per position.
                                 # Was 14 with a flat sky, then 26. With the
                                 # real backdrop ~44 cells change per position
                                 # on AVERAGE, so any cap below that runs a
                                 # permanent deficit: the stream never catches
                                 # up and the picture drifts further from the
                                 # truth the longer you drive (12.4% peak
                                 # error at 26). 64 clears the average with
                                 # headroom.
BURST = 160                      # cap for a position that has to repaint a
                                 # large part of the screen at once (cresting
                                 # a hill, a tunnel mouth: 250-276 cells in a
                                 # single step). No affordable steady cap
                                 # covers those, and clamping them to MAXUPD
                                 # left visible tearing for 10-30 positions
                                 # afterwards. Bursts are rare (0-9% of
                                 # positions) so the average VBlank cost
                                 # barely moves.
BURSTAT = 120                    # ... applied when this many cells are stale
PRIME = 25                       # positions of display-off priming at level
                                 # start. The ship SPAWNS at position 24, so
                                 # start_level() seeks 0..24 before the first
                                 # visible frame. Position 0 is a full
                                 # keyframe, but if 1..24 are capped at MAXUPD
                                 # the seek arrives with ~24 positions of
                                 # stale cells still on screen -- the very
                                 # first thing the player looks at. Priming
                                 # through the spawn makes the opening frame
                                 # exact. (These are applied with the display
                                 # off, so they cost load time, not VBlank.)
VQTOL = 12                       # near-duplicate merge tolerance (pixels)
NCOL = 15                        # road colours (+1 flat backdrop) = 16 CRAM
CELL_TILE0 = 64
SHIP_TILES, SHIP_TILTS = 12, [0, 2, 3, 4, 6]
NTILT = len(SHIP_TILTS)
NEXPL = 14
MAXDELTA = 384                   # normal deltas fit in this (largest measured
                                 # burst blob is 375 B)
MAXPRIME = 1600                  # priming deltas (display off) may be larger
KEEP_BG = False                  # set by --keepbg: restore the real backdrop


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


def sms_rgb(rgb6):
    """VGA 6-bit-per-channel (0..63) -> SMS 2-bit-per-channel BGR byte.

    NOTE: >>4, not >>2. Shifting by 2 leaves a 4-bit value that overflows
    the SMS's 2-bit channels and saturates most of the palette to white.
    """
    r, g, b = (min(3, int(v) >> 4) for v in rgb6)
    return r | (g << 2) | (b << 4)


class Dict8:
    """Global tile dictionary with near-duplicate merging."""
    def __init__(self, tol):
        self.tol = tol
        self.pix = []            # list of (64,) uint8
        self.exact = {}          # exact bytes -> id
        self.buckets = {}        # lsh key -> [ids]

    @staticmethod
    def _key(t):
        q = t.reshape(8, 8).reshape(4, 2, 4, 2).mean(axis=(1, 3)).astype(np.uint8) >> 1
        return q.tobytes()

    def get(self, tile):
        kb = tile.tobytes()
        hit = self.exact.get(kb)
        if hit is not None:
            return hit
        k = self._key(tile)
        best, bd = -1, 999
        for c in self.buckets.get(k, ()):
            d = int((self.pix[c] != tile).sum())
            if d < bd:
                bd, best = d, c
                if d == 0:
                    break
        if best >= 0 and bd <= self.tol:
            self.exact[kb] = best
            return best
        idx = len(self.pix)
        self.pix.append(tile)
        self.exact[kb] = idx
        self.buckets.setdefault(k, []).append(idx)
        return idx


def smooth_backdrop(bg, pal):
    """Median-filter the static backdrop before it is quantised.

    The world backdrops are photographic 256-colour VGA art that leans hard
    on ordered dithering: neighbouring pixels alternate between two source
    colours to fake a third. Nearest-neighbour quantisation to our 15 CRAM
    slots keeps that alternation but loses the blend, so a smooth fiery sky
    turns into salt-and-pepper speckle -- and, worse, every dither phase
    becomes a DIFFERENT 8x8 tile, which is pure cost in the dictionary.

    A 3x3 median in RGB collapses the dither to the colour it was faking.
    It is applied only to the backdrop sidecar, never to the road: road
    pixels are flat-shaded and their edges must stay sharp.
    """
    h, w = H, W
    rgb = pal[bg.reshape(h, w)].astype(np.int32)          # (h,w,3)
    padded = np.pad(rgb, ((1, 1), (1, 1), (0, 0)), mode='edge')
    stack = np.stack([padded[dy:dy + h, dx:dx + w]
                      for dy in range(3) for dx in range(3)])   # (9,h,w,3)
    med = np.median(stack, axis=0)                        # (h,w,3)
    # map each smoothed pixel back to the nearest source palette index, so
    # the rest of the pipeline keeps working in index space
    flat = med.reshape(-1, 3)
    p32 = pal.astype(np.int32)
    out = np.empty(flat.shape[0], np.uint8)
    for i in range(0, flat.shape[0], 4096):
        chunk = flat[i:i + 4096]
        d = ((chunk[:, None, :] - p32[None, :, :]) ** 2).sum(2)
        out[i:i + 4096] = np.argmin(d, axis=1).astype(np.uint8)
    return out


def load_level(entry):
    """Render a level and return canonical cells + palette."""
    subprocess.run(['./build/dump_road2', 'gamedata', str(entry), 'lv/e.win'],
                   capture_output=True, check=True)
    a = np.memmap('lv/e.win', dtype=np.uint8, mode='r').reshape(-1, H, W)
    n = a.shape[0]
    pal = np.frombuffer(open('lv/e.win.pal', 'rb').read(),
                        dtype=np.uint8).reshape(256, 3)
    bg = np.fromfile('lv/e.win.bg', dtype=np.uint8)
    if KEEP_BG:
        bg = smooth_backdrop(bg, pal)
    grid = open('lv/e.win.grid', 'rb').read()

    samp = np.asarray(a[::max(1, n // 120)])
    if KEEP_BG:
        # Put the real backdrop back: every 255 marker becomes the pixel the
        # static backdrop has at that position. The palette must then cover
        # road AND sky, so both are sampled together and share the 15 slots.
        bg2 = bg.reshape(H, W)
        samp = samp.copy()
        for i in range(samp.shape[0]):
            fr = samp[i]
            fr[fr == 255] = bg2[fr == 255]
        u, c = np.unique(samp, return_counts=True)
    else:
        u, c = np.unique(samp, return_counts=True)
        m = u != 255
        u, c = u[m], c[m]

    # --- palette selection ------------------------------------------------
    # CRITICAL: choose the 15 entries in SMS COLOUR SPACE, not in the source
    # VGA space. The CRAM has only 2 bits per channel (64 colours total), so
    # ranking the 256 source indices by frequency and then crushing each to
    # 2 bits collapses them: the level-1 backdrop picked 15 distinct source
    # reds that quantised to 6 copies of black plus 2 copies of the same red,
    # which is what made the restored sky read as noise. Instead, quantise
    # first, accumulate the pixel count of every DISTINCT SMS colour, and
    # keep the 15 most common of those -- 15 genuinely different colours.
    p6 = pal.astype(np.int32)
    weight = {}
    for idx, cnt in zip(u.tolist(), c.tolist()):
        weight[sms_rgb(pal[idx])] = weight.get(sms_rgb(pal[idx]), 0) + cnt
    order = sorted(weight, key=lambda k: -weight[k])[:NCOL]
    while len(order) < NCOL:                        # pad short palettes
        order.append(order[-1] if order else 0)

    def unq(v):                                     # SMS byte -> 0..63 VGA
        return np.array([(v & 3) * 21, ((v >> 2) & 3) * 21, ((v >> 4) & 3) * 21],
                        dtype=np.int32)

    cr = np.stack([unq(v) for v in order])
    lut = np.zeros(256, np.uint8)
    for v in range(256):
        if v == 255 and not KEEP_BG:
            continue
        lut[v] = int(np.argmin(((cr - p6[v])**2).sum(1))) + 1
    if not KEEP_BG:
        lut[255] = 0

    # entry 0 is the letterbox/background colour. With the backdrop kept it
    # is only ever seen outside the viewport, so black is right; without it,
    # it doubles as the flat sky.
    if KEEP_BG:
        cram = [0] + list(order)
    else:
        bu, bc = np.unique(bg, return_counts=True)
        skyidx = int(bu[np.argmax(bc)])
        cram = [sms_rgb(pal[skyidx])] + list(order)

    cells = np.empty((n, NCELLS, 64), np.uint8)
    bgflat = bg.reshape(H, W)
    for i in range(0, n, 512):
        chunk = np.asarray(a[i:i+512])
        if KEEP_BG:
            chunk = chunk.copy()
            mask = chunk == 255
            if mask.any():
                # broadcast the static backdrop over the marker pixels
                bgtile = np.broadcast_to(bgflat, chunk.shape)
                chunk[mask] = bgtile[mask]
        b = lut[chunk]
        c2 = b.reshape(-1, TH, 8, TW, 8).transpose(0, 1, 3, 2, 4)
        c2 = np.ascontiguousarray(c2).reshape(-1, TH, TW, 8, 8)
        c2[:, :, :TW//2, :, :] = c2[:, :, :TW//2, :, ::-1]   # half-mirror
        cells[i:i+512] = c2.reshape(-1, NCELLS, 64)
    os.remove('lv/e.win')
    return n, cells, cram, grid


def encode_level(n, cells, gdict):
    """Forward-only lossy selection; emit one delta blob per position."""
    uniq, inv = np.unique(cells.reshape(-1, 64), axis=0, return_inverse=True)
    ids = inv.reshape(n, NCELLS).astype(np.int64)
    gmap = {}                                   # local uniq id -> global id
    shown = np.full(NCELLS, -1, np.int64)
    blobs = []
    for f in range(n):
        cur = ids[f]
        cand = np.flatnonzero(cur != shown)
        ch = cand
        if len(cand):
            first = shown[cand] < 0
            d = np.full(len(cand), 999, np.int64)
            nf = ~first
            if nf.any():
                d[nf] = (uniq[cur[cand[nf]]] != uniq[shown[cand[nf]]]).sum(1)
            # Budget-filling selection: MINDIFF only skips cells that are
            # already essentially right; whenever there is spare budget we
            # spend it on the most-wrong cells rather than leaving them
            # stale. (Gating on a large threshold instead stranded slightly
            # wrong cells forever -- 10.1% mean error vs 7.5% for this.)
            cand2, d2 = cand[d >= MINDIFF], d[d >= MINDIFF]
            if f < PRIME:
                cap = NCELLS
            elif len(cand) > BURSTAT:
                cap = BURST
            else:
                cap = MAXUPD
            if len(cand2) > cap:
                ch = np.sort(cand2[np.argsort(-d2, kind='stable')[:cap]])
            else:
                ch = cand2
            shown[ch] = cur[ch]
        buf = bytearray()
        i, cursor = 0, 0
        while i < len(ch):
            j = i
            while (j + 1 < len(ch) and ch[j+1] == ch[j] + 1
                   and j - i + 1 < 255):
                j += 1
            skip = int(ch[i]) - cursor
            while skip >= 255:
                buf += bytes((255, 0))
                skip -= 254
            buf.append(skip)
            buf.append(j - i + 1)
            for k in range(i, j + 1):
                lid = int(cur[ch[k]])
                g = gmap.get(lid)
                if g is None:
                    g = gdict.get(uniq[lid])
                    gmap[lid] = g
                buf += struct.pack('<H', g)
            cursor = int(ch[j]) + 1
            i = j + 1
        buf += b'\0\0'
        # LENGTH PREFIX. Without the old frame_ofs[] table the decoder had to
        # walk the run headers in the paged ROM window just to learn how many
        # bytes to copy -- reading the whole delta twice, which cost more
        # than the table ever saved. One byte per position buys it back;
        # prefix 0 escapes to a 2-byte length for the big priming frames.
        if len(buf) < 255:
            buf = bytes((len(buf),)) + bytes(buf)
        else:
            buf = bytes((0, len(buf) & 0xff, len(buf) >> 8)) + bytes(buf)
        lim = MAXPRIME if f < PRIME else MAXDELTA
        if len(buf) > lim:
            sys.exit(f'delta {len(buf)} B exceeds limit {lim} at f={f}')
        blobs.append(bytes(buf))
    return blobs


def main():
    args = sys.argv[1:]
    keepbg = '--keepbg' in args
    if keepbg:
        args.remove('--keepbg')
    global KEEP_BG
    KEEP_BG = keepbg
    levels = [int(x) for x in args] or list(range(1, 31))
    print(f'encoding {len(levels)} level(s), '
          f'backdrop {"KEPT" if keepbg else "removed"}')
    gdict = Dict8(VQTOL)
    lv = []
    for e in levels:
        n, cells, cram, grid = load_level(e)
        blobs = encode_level(n, cells, gdict)
        del cells
        lv.append(dict(entry=e, n=n, cram=cram, grid=grid, blobs=blobs))
        print(f'lv{e:2d}: {n:5d} fr  delta {sum(map(len,blobs))/1024:6.1f} KB'
              f'  dict {len(gdict.pix):6d} ({len(gdict.pix)*32/1024:6.0f} KB)',
              flush=True)

    ntiles = len(gdict.pix)
    if ntiles > 65535:
        sys.exit(f'dictionary {ntiles} > 65535, u16 tile ids overflow')

    # ---- ship + explosion sprites (level independent) -------------------
    cars = open('lv/l01.win.cars', 'rb').read()
    nsp = cars[0] | (cars[1] << 8)
    sp = np.frombuffer(cars[2:], dtype=np.uint8).reshape(nsp, 24, 29)
    pal1 = np.frombuffer(open('lv/l01.win.pal', 'rb').read(),
                         dtype=np.uint8).reshape(256, 3)
    from collections import Counter
    scnt = Counter()
    for t in SHIP_TILTS:
        img = sp[14 + 9 * t]
        for v, k in zip(*np.unique(img, return_counts=True)):
            if v:
                scnt[int(v)] += int(k)
    for e in range(NEXPL):
        for v, k in zip(*np.unique(sp[e], return_counts=True)):
            if v:
                scnt[int(v)] += int(k)
    sidx = [v for v, _ in scnt.most_common(15)]
    while len(sidx) < 15:
        sidx.append(0)
    sppal = [0] + [sms_rgb(pal1[i]) for i in sidx]
    p6 = pal1.astype(np.int32)
    cr = p6[sidx]
    slut = np.zeros(256, np.uint8)
    for v in range(256):
        slut[v] = int(np.argmin(((cr - p6[v])**2).sum(1))) + 1

    def strip(indices):
        out = bytearray()
        for s in indices:
            canvas = np.zeros((24, 32), np.uint8)
            img = sp[s]
            q = slut[img]
            q[img == 0] = 0
            canvas[:, 1:30] = q
            for ty in range(3):
                for tx in range(4):
                    out += planar(canvas[ty*8:ty*8+8, tx*8:tx*8+8])
        return bytes(out)

    ship_tiles = strip([14 + 9 * t for t in SHIP_TILTS])
    expl_tiles = strip(range(NEXPL))

    # ---- bank packing ----------------------------------------------------
    # layout: [tiles ...][grids ...][deltas ...]   (sprites live in code)
    banks = []
    tdata = b''.join(planar(t.reshape(8, 8)) for t in gdict.pix)
    for i in range(0, ntiles, 512):
        banks.append(bytearray(tdata[i*32:(i+512)*32]))
    n_tile_banks = len(banks)

    grid_loc = []
    for L in lv:
        g = L['grid'][8:]                       # strip the 8-byte header
        if not banks or len(banks[-1]) + len(g) > BANK:
            banks.append(bytearray())
        grid_loc.append((len(banks)-1, len(banks[-1])))
        banks[-1] += g

    start_loc = []
    for L in lv:
        if not banks:
            banks.append(bytearray())
        for i, b in enumerate(L['blobs']):
            if BANK - len(banks[-1]) < ((MAXPRIME if i < PRIME else MAXDELTA) + 3):
                banks[-1] += b'\0' * (BANK - len(banks[-1]))
                banks.append(bytearray())
            if i == 0:
                start_loc.append((len(banks)-1, len(banks[-1])))
            banks[-1] += b
    nbanks = len(banks)

    with open('gen/bank_data.bin', 'wb') as fh:
        for b in banks:
            fh.write(bytes(b) + b'\0' * (BANK - len(b)))
    total_kb = (nbanks + 2) * 16
    print(f'\ntiles {ntiles} in banks 0..{n_tile_banks-1}, '
          f'{nbanks} data banks, ROM {total_kb} KB')
    if total_kb > 4096:
        sys.exit(f'ROM {total_kb} KB exceeds the 4 MB cartridge')

    # ---- physics tables --------------------------------------------------
    coltab = [min(6, cc // 0x2e) for cc in range(0x142)]
    ttab = []
    for v in range(512):
        m = int(np.fix((v - 0x31) / 0x2e))
        ttab.append(0x17 - ((v - 0x31) - m * 0x2e) + 128)

    maxrows = max((L['grid'][6] | (L['grid'][7] << 8)) for L in lv)

    def carr(name, data, typ='unsigned char', per=16, fmt='0x%02x'):
        s = [f'const {typ} {name}[] = {{']
        for i in range(0, len(data), per):
            s.append('  ' + ','.join(fmt % v for v in data[i:i+per]) + ',')
        return '\n'.join(s + ['};'])

    D0 = 2
    with open('gen/video_data.h', 'w') as fh:
        fh.write('/* generated by tools/encode_all.py -- do not edit */\n'
                 '#ifndef VIDEO_DATA_H\n#define VIDEO_DATA_H\n\n')
        for k, v in [('NLEVELS', len(lv)), ('VID_CELLS', NCELLS),
                     ('VID_TW', TW), ('VID_TH', TH), ('VID_NTILES', ntiles),
                     ('CELL_TILE0', CELL_TILE0), ('SHIP_TILES', SHIP_TILES),
                     ('SHIP_NTILT', NTILT), ('DATA_BANK0', D0),
                     ('TILE_BANK0', D0), ('MAXROWS', maxrows),
                     ('MAXDELTA', MAXDELTA), ('MAXPRIME', MAXPRIME),
                     ('PRIME', PRIME), ('WIN_TILE_Y', 2),
                     ('WIN_X', 32), ('WIN_Y', 1),
                     # full-screen row the window is cropped at; must
                     # match WIN_Y in tools/dump_road2.c. The ship's
                     # 0x9d-alt is a full-screen row, so the engine
                     # needs this, not WIN_Y, to place the sprite.
                     ('WIN_CROP_Y', 33), ('NEXPL', NEXPL),
                     ('BANK_SIZE', BANK)]:
            fh.write(f'#define {k:14s} {v}\n')
        fh.write('\n'
                 'extern const unsigned char level_cram[NLEVELS][16];\n'
                 'extern const unsigned char level_rows[NLEVELS];\n'
                 'extern const unsigned int  level_gravity[NLEVELS];\n'
                 'extern const unsigned int  level_word2[NLEVELS];\n'
                 'extern const unsigned int  level_word3[NLEVELS];\n'
                 'extern const unsigned char grid_bank[NLEVELS];\n'
                 'extern const unsigned int  grid_ofs[NLEVELS];\n'
                 'extern const unsigned char start_bank[NLEVELS];\n'
                 'extern const unsigned int  start_ofs[NLEVELS];\n'
                 'extern const unsigned char sprite_palette[16];\n'
                 'extern const unsigned char ship_tiles[];\n'
                 'extern const unsigned char expl_tiles[];\n'
                 'extern const unsigned char blank_tile[32];\n'
                 'extern const unsigned char tilt_map[7];\n'
                 'extern const signed char   pan_tab[7];\n'
                 'extern const unsigned char col_tab[];\n'
                 'extern const unsigned char t_tab[];\n'
                 '\n#endif\n')

    with open('gen/video_data.c', 'w') as fh:
        fh.write('/* generated by tools/encode_all.py -- do not edit */\n'
                 '#include "video_data.h"\n\n')
        fh.write('const unsigned char level_cram[NLEVELS][16] = {\n')
        for L in lv:
            fh.write('  {' + ','.join('0x%02x' % c for c in L['cram']) + '},\n')
        fh.write('};\n\n')
        rows = [L['grid'][6] | (L['grid'][7] << 8) for L in lv]
        fh.write(carr('level_rows', rows) + '\n\n')
        for nm, off in (('level_gravity', 0), ('level_word2', 2),
                        ('level_word3', 4)):
            fh.write(carr(nm, [L['grid'][off] | (L['grid'][off+1] << 8)
                               for L in lv], 'unsigned int', 12, '%d') + '\n\n')
        fh.write(carr('grid_bank', [b + D0 for b, _ in grid_loc]) + '\n\n')
        fh.write(carr('grid_ofs', [0x8000 + o for _, o in grid_loc],
                      'unsigned int', 12, '0x%04x') + '\n\n')
        fh.write(carr('start_bank', [b + D0 for b, _ in start_loc]) + '\n\n')
        fh.write(carr('start_ofs', [0x8000 + o for _, o in start_loc],
                      'unsigned int', 12, '0x%04x') + '\n\n')
        fh.write(carr('sprite_palette', sppal) + '\n\n')
        fh.write(carr('ship_tiles', ship_tiles) + '\n\n')
        fh.write(carr('expl_tiles', expl_tiles) + '\n\n')
        fh.write(carr('blank_tile', planar(np.zeros((8, 8), np.uint8))) + '\n\n')
        tmap = [min(range(NTILT), key=lambda k: abs(SHIP_TILTS[k] - t))
                for t in range(7)]
        fh.write(carr('tilt_map', tmap) + '\n\n')
        fh.write(carr('pan_tab', [-1, -1, -1, 0, 1, 2, 4],
                      'signed char', 8, '%d') + '\n\n')
        fh.write(carr('col_tab', coltab) + '\n\n')
        fh.write(carr('t_tab', ttab) + '\n')

    with open('data/video_meta.txt', 'w') as fh:
        fh.write(f'levels {len(lv)}\ntiles {ntiles}\nbanks {nbanks}\n'
                 f'rom_kb {total_kb}\nmaxrows {maxrows}\n')


if __name__ == '__main__':
    main()
