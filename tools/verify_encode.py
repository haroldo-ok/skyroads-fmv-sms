#!/usr/bin/env python3
"""Reconstruct the decoder's screen from the encoded stream and compare it
to the ideal quantized frames. This proves the lossy caps (THRESH/MAXUPD)
converge instead of leaving permanent garbage on screen."""
import numpy as np
from collections import Counter
from PIL import Image

W, H, VIEW_H = 320, 200, 138
WIN_X, WIN_Y, WIN_W, WIN_H = 32, 10, 256, 96
TW, TH = 32, 12
NCELLS = TW * TH
THRESH, SNAPIVL, MAXUPD = 8, 8, 22

raw = np.fromfile('data/road1.raw', dtype=np.uint8).reshape(-1, H, W)
view = raw[:, 32:32 + VIEW_H, :]
n = view.shape[0]
vga = np.frombuffer(open('data/road1.raw.pal', 'rb').read(),
                    dtype=np.uint8).reshape(256, 3)
pr, pg, pb = vga[:, 0] >> 4, vga[:, 1] >> 4, vga[:, 2] >> 4
sms = pr | (pg << 2) | (pb << 4)
cnt = Counter()
u, c = np.unique(view, return_counts=True)
for a, b in zip(u, c):
    cnt[int(sms[a])] += int(b)
bgpal = [x for x, _ in cnt.most_common(16)]
lut = np.zeros(256, np.uint8)
for i in range(256):
    d = [(int(pr[i]) - (s & 3))**2 + (int(pg[i]) - ((s >> 2) & 3))**2 +
         (int(pb[i]) - ((s >> 4) & 3))**2 for s in bgpal]
    lut[i] = int(np.argmin(d))
win = lut[view[:, WIN_Y:WIN_Y + WIN_H, WIN_X:WIN_X + WIN_W]]
cells = win.reshape(n, TH, 8, TW, 8).transpose(0, 1, 3, 2, 4)
cells = np.ascontiguousarray(cells).reshape(n, NCELLS, 64)
uniq, inv = np.unique(cells.reshape(-1, 64), axis=0, return_inverse=True)
ids = inv.reshape(n, NCELLS)

# replay exactly what the encoder/decoder pair does
shown = np.zeros(NCELLS, np.int64) - 1
err = []
recon = []
for f in range(n):
    cur = ids[f]
    if f % SNAPIVL == 0:
        shown = cur.copy()
    else:
        cand = np.flatnonzero(cur != shown)
        if len(cand):
            d = (uniq[cur[cand]] != uniq[shown[cand]]).sum(1)
            changed = cand[d > THRESH]
            if len(changed) > MAXUPD:
                d2 = (uniq[cur[changed]] != uniq[shown[changed]]).sum(1)
                changed = np.sort(changed[np.argsort(-d2, kind='stable')[:MAXUPD]])
            shown[changed] = cur[changed]
    wrong = (uniq[shown] != uniq[cur]).sum()
    err.append(wrong)
    recon.append(shown.copy())
err = np.array(err)
tot = NCELLS * 64
print(f'pixel error vs ideal: mean {100*err.mean()/tot:.2f}% '
      f'p95 {100*np.percentile(err,95)/tot:.2f}% max {100*err.max()/tot:.2f}%')
print(f'positions with >2% wrong pixels: {(err > 0.02*tot).sum()} of {n}')

disp = np.array([[(c & 3)*85, ((c >> 2) & 3)*85, ((c >> 4) & 3)*85]
                 for c in bgpal], np.uint8)


def img(idsvec):
    t = uniq[idsvec].reshape(TH, TW, 8, 8).transpose(0, 2, 1, 3)
    return disp[t.reshape(WIN_H, WIN_W)]


sheet = Image.new('RGB', (WIN_W * 2, WIN_H * 3))
for r, f in enumerate([120, 240, 400]):
    sheet.paste(Image.fromarray(img(ids[f])), (0, r * WIN_H))
    sheet.paste(Image.fromarray(img(recon[f])), (WIN_W, r * WIN_H))
sheet.save('shots/verify_encode.png')
print('wrote shots/verify_encode.png (left = ideal, right = decoded)')
