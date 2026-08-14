#!/usr/bin/env python3
"""Drive every level through the level-select screen and check it works.

For each road this navigates the menu grid to that level, starts it, and
asserts:

  * the correct level loaded, with the row count ROADS.LZS says it has;
  * the road viewport is actually drawn (>= 6 distinct colours, i.e. the
    tilemap was rebuilt after the menu overwrote it);
  * the level starts alive, and the video follows the ship forward;
  * the PSG is being fed -- the engine hum tracks the throttle;
  * a standstill jump lands and SETTLES without dying. This is the check
    that catches the miscompiled landing bounce (see tests/jump.txt): the
    death arrived ~14 ticks after touchdown, on 11 of the 12 roads, so it
    needs a long settle window rather than a couple of frames.

Note the run is NOT required to survive: holding full throttle blind will
drive into a hole on many roads, and the engine correctly restarts the level.
The forward-progress check therefore runs before the death window.

Usage: sweep_levels.py [rom] [noi]
"""
from __future__ import annotations

import subprocess
import sys
from pathlib import Path

ROM = sys.argv[1] if len(sys.argv) > 1 else "release/skyroads.sms"
NOI = sys.argv[2] if len(sys.argv) > 2 else "release/skyroads.noi"
SCRATCH = Path("tests/_sweep.txt")


def nlevels() -> int:
    for line in Path("gen/video_data.h").read_text().splitlines():
        if line.startswith("#define NLEVELS"):
            return int(line.split()[2])
    raise SystemExit("NLEVELS not found in gen/video_data.h")


GRID_COLS = 4


def expected_rows(n: int) -> list[int]:
    d = Path("gamedata/ROADS.LZS").read_bytes()
    return [(d[e * 4 + 2] | (d[e * 4 + 3] << 8)) // 14 for e in range(1, n + 1)]


def script_for(level: int, rows: int) -> str:
    col, row = level % GRID_COLS, level // GRID_COLS
    s = [f"symbols {NOI}", "run 40", "tap 1", "run 30"]
    for _ in range(row):
        s += ["tap down", "run 6"]
    for _ in range(col):
        s += ["tap right", "run 6"]
    s += [
        "tap 1",
        "waituntil loading == 0 1500",
        "run 30",
        f"expect cur_level == {level}",
        f"expect lv_rows == {rows}",
        "expectcolors 6",
        "expect end_state == 0",
        # the video follows the ship away from the spawn (position 24)
        "hold up",
        "waituntil shown_pos > 34 400",
        # the engine hum is running while the throttle is held
        "psgreset",
        "run 120",
        "psgwrites > 10",
        # Jump and settle. This must be judged from a KNOWN-GOOD state: the
        # throttle run above deliberately drives blind and often coasts into
        # a hole, so restart the level first and jump from the spawn, where
        # the deck is solid on every road.
        # Release the throttle BEFORE restarting. The script used to leave
        # `hold up` engaged across the restart, so the fresh level began
        # accelerating from frame 0 and the ship had already coasted off the
        # spawn by the time the jump was tested. That was harmless only
        # while the engine was slow enough not to travel far in 40 frames;
        # once physics got faster it drove straight off the short decks on
        # levels 2 and 10. The jump must be judged from a standstill.
        "hold none",
        "poke game_over 2",
        # the restart is driven by the game loop, not the poke: wait for the
        # reload to actually start (loading goes 1) before waiting for it to
        # finish, otherwise 'loading == 0' matches the pre-restart state.
        "waituntil loading == 1 600",
        "waituntil loading == 0 1500",
        "run 40",
        "expect end_state == 0",
        "hold 1",
        "run 10",
        "hold none",
        # 60 frames is ~36 physics ticks: long enough to cover the landing
        # AND the whole post-landing bounce settle (the miscompiled bounce
        # killed the ship ~14 ticks after touchdown), but short enough that
        # roads whose deck ends just past the spawn -- levels 2 and 10 both
        # do -- have not yet drifted off the end while sitting still.
        "run 60",
        "expect end_state == 0",
    ]
    return "\n".join(s) + "\n"


def main() -> int:
    n = nlevels()
    rows = expected_rows(n)
    bad = []
    for lv in range(n):
        SCRATCH.write_text(script_for(lv, rows[lv]))
        out = subprocess.run(["smstest", ROM, str(SCRATCH)],
                             capture_output=True, text=True).stdout
        ok = "ALL PASSED" in out
        if not ok:
            bad.append((lv + 1, [l for l in out.splitlines() if "FAIL" in l]))
        print(f"L{lv+1:02d}{'.' if ok else 'X'}",
              end="" if (lv + 1) % 10 else "\n", flush=True)
    SCRATCH.unlink(missing_ok=True)
    if bad:
        print("\nFAILURES:")
        for lv, lines in bad:
            print(f"  level {lv}: {lines}")
        return 1
    print(f"\n{n}/{n} levels: load, render, drive and sound.")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
