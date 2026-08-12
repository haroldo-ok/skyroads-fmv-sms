#!/usr/bin/env python3
"""Compare the encoded stream against the ideal render for a level.

Replays exactly what the Z80 decoder would show (forward-only deltas, same
THRESH/MAXUPD, same half-mirror folding, same VQ dictionary) and reports the
per-frame pixel error against the ideal canonical-colour image. Also writes a
side-by-side PNG so the result can be eyeballed, not just scored.
"""
import numpy as np, subprocess, os, sys
sys.path.insert(0, 'tools')
from PIL import Image

H, W, NCELLS = 96, 256, 384
TW, TH = 32, 12
MINDIFF, MAXUPD, NCOL, PRIME = 1, 14, 15, 1


def build(entry):
    subprocess.run(['./build/dump_road2', 'gamedata', str(entry), 'lv/vf.win'],
                   capture_output=True, check=True)
    a = np.memmap('lv/vf.win', dtype=np.uint8, mode='r').reshape(-1, H, W)
    n = a.shape[0]
    pal = np.frombuffer(open('lv/vf.win.pal', 'rb').read(),
                        dtype=np.uint8).reshape(256, 3)
    samp = np.asarray(a[::max(1, n // 120)])
    u, c = np.unique(samp, return_counts=True)
    m = u != 255
    u, c = u[m], c[m]
    chosen = u[np.argsort(-c)][:NCOL]
    p6 = pal.astype(np.int32)
    cr = p6[chosen]
    lut = np.zeros(256, np.uint8)
    for v in range(256):
        if v != 255:
            lut[v] = int(np.argmin(((cr - p6[v])**2).sum(1))) + 1
    lut[255] = 0
    bg = np.fromfile('lv/vf.win.bg', dtype=np.uint8)
    bu, bc = np.unique(bg, return_counts=True)
    rgb = np.zeros((16, 3), np.uint8)
    rgb[0] = (np.minimum(3, pal[int(bu[np.argmax(bc)])] >> 4) * 85)
    for i, ci in enumerate(chosen):
        rgb[i+1] = (np.minimum(3, pal[ci] >> 4) * 85)
    cells = np.empty((n, NCELLS, 64), np.uint8)
    for i in range(0, n, 512):
        b = lut[np.asarray(a[i:i+512])]
        c2 = b.reshape(-1, TH, 8, TW, 8).transpose(0, 1, 3, 2, 4)
        c2 = np.ascontiguousarray(c2).reshape(-1, TH, TW, 8, 8)
        c2[:, :, :TW//2, :, :] = c2[:, :, :TW//2, :, ::-1]
        cells[i:i+512] = c2.reshape(-1, NCELLS, 64)
    os.remove('lv/vf.win')
    return n, cells, rgb


def render(cellpix):
    """cells (384,64) in mirrored space -> a viewable 96x256 image."""
    g = cellpix.reshape(TH, TW, 8, 8).copy()
    g[:, :TW//2] = g[:, :TW//2, :, ::-1]          # undo the H-flip
    return g.transpose(0, 2, 1, 3).reshape(H, W)


def main():
    entry = int(sys.argv[1]) if len(sys.argv) > 1 else 1
    n, cells, rgb = build(entry)
    uniq, inv = np.unique(cells.reshape(-1, 64), axis=0, return_inverse=True)
    ids = inv.reshape(n, NCELLS).astype(np.int64)
    shown = np.full(NCELLS, -1, np.int64)
    disp = np.zeros((NCELLS, 64), np.uint8)
    errs, ups = [], []
    shots = []
    for f in range(n):
        cur = ids[f]
        cand = np.flatnonzero(cur != shown)
        if len(cand):
            first = shown[cand] < 0
            d = np.full(len(cand), 999, np.int64)
            nf = ~first
            if nf.any():
                d[nf] = (uniq[cur[cand[nf]]] != uniq[shown[cand[nf]]]).sum(1)
            cand2, d2 = cand[d >= MINDIFF], d[d >= MINDIFF]
            cap = 384 if f < PRIME else MAXUPD
            if len(cand2) > cap:
                ch = np.sort(cand2[np.argsort(-d2, kind='stable')[:cap]])
            else:
                ch = cand2
            shown[ch] = cur[ch]
            disp[ch] = uniq[cur[ch]]
            ups.append(len(ch))
        errs.append(float((disp != cells[f]).mean()))
        if f in (n//4, n//2, (3*n)//4):
            shots.append((render(disp), render(cells[f])))
    errs = np.array(errs)
    print(f'level {entry}: {n} frames')
    print(f'  pixel error  mean {100*errs.mean():.2f}%  '
          f'p95 {100*np.percentile(errs,95):.2f}%  max {100*errs.max():.2f}%')
    print(f'  tiles/pos    mean {np.mean(ups):.1f}  max {max(ups)}')
    rows = []
    for got, want in shots:
        pair = np.concatenate([rgb[got], rgb[want]], axis=1)
        rows.append(pair)
    img = np.concatenate(rows, axis=0)
    Image.fromarray(img).resize((img.shape[1]*2, img.shape[0]*2),
                                Image.NEAREST).save(f'shots/verify_lv{entry}.png')
    print(f'  wrote shots/verify_lv{entry}.png (left = SMS, right = ideal)')


main()
