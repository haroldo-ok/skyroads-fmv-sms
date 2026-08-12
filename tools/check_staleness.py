#!/usr/bin/env python3
"""Measure how far the DISPLAYED frame drifts from the ideal frame.

This is the metric that was wrong for two builds running, and it is worth
explaining why, because the failure was silent.

The decoder can only repaint MAXUPD cells per position. If more cells than
that change from one position to the next, the surplus is deferred -- and
because the stream is forward-only, a deferred cell stays wrong until the
encoder happens to pick it again. The deficit therefore ACCUMULATES: the
picture drifts further from the truth the longer you drive.

The trap: the encoder's per-position "error" (ideal vs the cells it chose to
send) looks small and stable, because it is computed against the ideal. The
quantity that matters is the error of the state actually ON SCREEN, which is
the running sum of everything never repainted. When the backdrop was restored
the average cells-changed-per-position rose to ~44 against a cap of 26, so
every position ran a deficit, and level 1 peaked at 12.4% wrong pixels while
the encoder's own numbers still read ~2.7%.

Levels are pixel-perfect for the first PRIME positions (they are primed with
the display off), which is exactly why the bug presented as "only the first
frame of each level renders correctly".

Usage:  python3 tools/check_staleness.py [--max-mean 1.0] [--max-peak 5.0]
"""
import argparse
import sys
import types

import numpy as np


def load_encoder():
    src = open('tools/encode_all.py').read()
    m = types.ModuleType('ea')
    exec(compile(src, 'tools/encode_all.py', 'exec'), m.__dict__)
    m.KEEP_BG = True
    return m


def nlevels():
    for line in open('gen/video_data.h'):
        if line.startswith('#define NLEVELS'):
            return int(line.split()[2])
    raise SystemExit('NLEVELS not found in gen/video_data.h')


def staleness(m, lvl):
    """Replay the encoder's own selection and score the on-screen state."""
    n, cells, cram, grid = m.load_level(lvl)
    uniq, inv = np.unique(cells.reshape(-1, 64), axis=0, return_inverse=True)
    ids = inv.reshape(n, m.NCELLS).astype(np.int64)
    shown = np.full(m.NCELLS, -1, np.int64)
    errs = np.empty(n)
    for f in range(n):
        cur = ids[f]
        cand = np.flatnonzero(cur != shown)
        if f < m.PRIME:
            cap = m.NCELLS
        elif len(cand) > m.BURSTAT:
            cap = m.BURST
        else:
            cap = m.MAXUPD
        if len(cand):
            first = shown[cand] < 0
            d = np.full(len(cand), 999, np.int64)
            nf = ~first
            if nf.any():
                d[nf] = (uniq[cur[cand[nf]]] != uniq[shown[cand[nf]]]).sum(1)
            cand2, d2 = cand[d >= m.MINDIFF], d[d >= m.MINDIFF]
            if len(cand2) > cap:
                sel = np.sort(cand2[np.argsort(-d2, kind='stable')[:cap]])
            else:
                sel = cand2
            shown[sel] = cur[sel]
        # the pixels actually on screen vs the pixels that should be
        errs[f] = (uniq[shown] != uniq[cur]).mean()
    return errs


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--max-mean', type=float, default=1.0,
                    help='fail if any level averages worse than this %%')
    ap.add_argument('--max-peak', type=float, default=5.0,
                    help='fail if any single position is worse than this %%')
    args = ap.parse_args()

    m = load_encoder()
    n = nlevels()
    print(f'MAXUPD={m.MAXUPD} BURST={m.BURST}@{m.BURSTAT} PRIME={m.PRIME}')
    bad = 0
    for lvl in range(1, n + 1):
        e = staleness(m, lvl) * 100.0
        prime_ok = e[:m.PRIME].max() < 1e-9
        flag = ''
        if e.mean() > args.max_mean or e.max() > args.max_peak:
            flag = '   <-- FAIL'
            bad += 1
        if not prime_ok:
            flag += '   <-- primed frames not exact'
            bad += 1
        print(f'  lv{lvl}: {len(e):4d} pos  mean {e.mean():6.3f}%  '
              f'peak {e.max():6.2f}%  over-5%: {int((e > 5).sum()):3d}{flag}')
    if bad:
        print(f'\nFAILED: {bad} level(s) exceed the staleness budget')
        return 1
    print(f'\nOK: all {n} levels within mean {args.max_mean}% / '
          f'peak {args.max_peak}%')
    return 0


if __name__ == '__main__':
    sys.exit(main())
