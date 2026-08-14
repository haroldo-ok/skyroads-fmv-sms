# SkyRoads for the Sega Master System — FMV port with full backdrops

A port of Bluemoon Interactive's **SkyRoads** (DOS, 1993) to the Sega Master
System, where the road is a **pre-rendered, position-indexed video stream**
rather than a runtime 3D renderer — but the game stays *playable*.

* Source of the engine/formats: [haroldo-ok/skyroads-32x](https://github.com/haroldo-ok/skyroads-32x)
* SMS toolchain/skill: [haroldo-ok/sega-master-system-skill-for-claude](https://github.com/haroldo-ok/sega-master-system-skill-for-claude)

Output ROM: **`release/skyroads.sms`** — 4 MB, Sega mapper, **8 levels with
their original painted backdrops**, a title screen, level select, and PSG
sound effects.

---

## The idea that makes this work

The Z80 cannot do SkyRoads' pseudo-3D at 8 MHz. But in the original, the road
viewport is a **pure function of one number** — the track position:

```c
/* skyroads-32x/src/core/render.c */
uint16_t pos = p->z / 0x2000;
const uint8_t *obj = r->exp[pos & 7];   /* which pre-baked span table */
int baserow      = pos >> 3;            /* which road row is nearest  */
```

The ship is drawn *separately, on top*. So the road for a whole level is a
finite set of pictures indexed by `pos`, and those can be rendered offline.

That is what keeps this a **game and not a movie**: the SMS runs the real
SkyRoads physics and *seeks* into the stream. Hold UP and the road rushes
past because `z` grows faster; hit a wall and it stops because `z` stops.
Video position is an *output* of the simulation, never a clock.

```
  buttons ──▶ SkyRoads physics (16-bit, ported 1:1) ──▶ z ──▶ pos = z/0x2000
                                                               │
                                             ship sprite ◀─────┼─────▶ video delta
                                                                       (tiles → VRAM)
```

---

## Fitting the levels into 4 MB

The first (512 KB, single-level) build cost **~290 KB per level**. Three
changes closed the gap, measured end to end:

| Change | Why it works | Effect |
| --- | --- | --- |
| **Median-filter the backdrop** | The world backdrops are photographic VGA art that leans on ordered dithering. Quantised naively to 15 CRAM slots the dither becomes speckle, and every dither phase becomes a *different* 8×8 tile. A 3×3 median collapses it to the colour it was faking — applied to the backdrop only, never the flat-shaded road. | **24%** of the dictionary (58,869 → 44,513 tiles) |
| **One global tile dictionary** | Road pixel values come from the constant `sr_quad[]` table, so they are already level-independent. Ranking each level's road colours to a canonical 1..15 makes identical geometry byte-identical across levels; only the 16-entry CRAM differs. | later levels reuse a large share of earlier tiles |
| **Half-mirror folding** | The road is left/right symmetric. Cells in the left half are mirrored before dictionary lookup; the tilemap's per-cell H-flip bit undoes it in hardware, set once at boot. | **~20%** of the dictionary, free |
| **Store only referenced tiles** | The old encoder shipped every unique tile in the level, but the lossy delta filter never uploads most of them. | **>50%** on its own |

Plus: near-duplicate merging (tiles within 12 differing pixels share an entry),
and **no snapshot stream** — playback is strictly forward, so a running
(bank, offset) cursor replaces the old per-position offset tables and the
41 KB/level of seek snapshots.

**Result: 52,761 shared tiles (1649 KB) + deltas = 2256 KB for 8 levels.**

### Backdrops, and why the level count dropped

An earlier build discarded the static backdrop entirely and painted a flat
sky. That was the single biggest space saving — the backdrop is 53% of the
window and by far the most tile-hungry part — but it cost the game its sense
of place, and it made the ship *look like it was sinking into the road*: with
nothing behind the deck, the road wedge read as extending past and below the
hull. (The physics and the sprite position were measured correct throughout;
the illusion was entirely the missing sky.)

The backdrops are back, and the level count went from 30 to **8** to pay for
it. The binding limit is not the 4 MB cartridge but the **16-bit tile id** in
the delta stream: at this fidelity 8 levels use 52,761 of the 65,535
available ids.

### The upload budget, and a bug worth describing

Once the sky was real, far more cells differ from position to position, and
getting the per-position upload budget wrong produced a failure that is easy
to miss and unpleasant to look at.

The decoder repaints at most `MAXUPD` cells per position. With the real
backdrop **~44 cells change per position on average**. At `MAXUPD = 26` every
single position therefore ran a deficit, and because the stream is
forward-only a deferred cell stays wrong until the encoder happens to pick it
again. The error *accumulates*: the picture drifts further from the truth the
longer you drive, showing up as horizontal streaks and stale blocks.

It hid because of how it was measured. The encoder's own per-position error —
ideal frame versus the cells it chose to send — stayed near 2.7% and looked
fine. The number that matters is the error of the state actually **on
screen**, the running sum of everything never repainted, and that peaked at
**12.4%**. Worse, positions `0..PRIME` are primed with the display off and are
pixel-exact, so every level *started* perfect and only degraded once you moved
— reported, accurately, as "only the first frame of each level renders
correctly".

The settings now are:

* `MAXUPD` = **64** tiles per position, comfortably above the ~44 average, so
  the steady state runs a surplus and stale cells get repaid instead of
  accumulating.
* `BURST` = **160** when more than `BURSTAT` = 120 cells are stale. Cresting a
  hill or entering a tunnel changes 250–276 cells in one step; no affordable
  steady cap covers that, and clamping those to `MAXUPD` left visible tearing
  for 10–30 positions afterwards. Bursts fire on 0–9% of positions, so the
  average VBlank cost barely moves. The decoder spends a matching **tile**
  budget per frame (`VRAM_BUDGET`) rather than a delta budget, so one burst
  can't overrun VBlank.
* `PRIME` = **25** positions. The ship spawns at position 24, so
  `start_level()` seeks 0..24 before the first visible frame. These deltas are
  applied with the display off, so they cost load time, not VBlank.

Measured over every position of all 8 levels: **0.108% mean, 3.80% worst
peak**, with no position above 5%. `tools/check_staleness.py` asserts this and
fails loudly (up to 46.9% on level 6) if the budget regresses.

---

## Layout and streaming

A 256×96 window (32×12 = 384 cells) over the road; the rest is letterboxed.
Every cell owns **one fixed VRAM tile slot**, so the tilemap is written once at
boot and *never touched* — a frame update is pure tile-pixel traffic.

```
VRAM tiles   0.. 59   ship sprite patterns (5 tilts × 12), reused by the explosion
                60    blank / letterbox
            64..447   the 384 road cells, one private slot each
```

Stream format per position, decoded by `apply_next()`:

```
<len>                        1 byte, or 0 escaping to a 16-bit length
  <skip> <count> <count × u16 tile_id LE>   ... repeated
  <0> <0>                    end of frame
```

`skip == 255, count == 0` means "skip 254 and continue". Position 0 of each
level is a full 384-cell keyframe, so a level load needs no VRAM pre-clear.

The **length prefix matters**: without it the decoder had to walk the run
headers in the paged ROM window just to size the copy, reading every delta
twice. Adding one byte per position took the main loop from **103 to 232**
iterations per 600 frames.

---

## Sound

`src/sfx.c` drives the SN76489 directly (port `0x7F`) instead of running a
tracker, because the video already owns most of VBlank. Each effect is a small
state machine ticked once per frame from the VBlank handler.

| Channel | Use |
| --- | --- |
| 0 | engine hum — a continuous tone whose pitch follows ship speed |
| 1 | jump / land chirps, level-complete arpeggio |
| 3 | noise — crash and fall |

The hum comes up with the throttle and is cut the instant a run ends, so a
crash is not scored by a continuing drone. There is **no music**: the game
ships with effects only.

---

## Building

```sh
bash tools/fetch_gamedata.sh     # downloads the freeware SkyRoads data
make                             # -> release/skyroads.sms  (gen/ is pre-built)
make playtest                    # scripted emulator run, asserts on state
make video                       # re-encode the levels (~3 min, needs $(SR))
make menu                        # rebuild the title art + font
make verify LEVEL=7              # score a level against the ideal render
python3 tools/sweep_levels.py    # every level via the level-select screen
```

`gen/` (the encoded video) ships pre-built, so the ROM builds with no external
dependencies. `make video` needs the reference core checked out alongside this
directory — override with `make video SR=/path/to/skyroads-32x`.

## Screens and controls

The ROM boots to a **title screen**, then a **level-select grid** of the 12
roads. The grid sizes itself from `NLEVELS`, so re-encoding with a different
level count needs no menu changes.

| Screen | Input | Action |
| --- | --- | --- |
| Title | Button 1 / 2 | go to level select |
| Select | D-pad | move the cursor |
| Select | Button 1 | start the highlighted level |
| Select | Button 2 | back to the title |
| In game | UP / DOWN | accelerate / brake |
| In game | LEFT / RIGHT | steer |
| In game | Button 1 / 2 | jump |

Dying retries the level; finishing advances to the next one.

Both menus reuse the road's pattern range (64..447) — safe because
`start_level()` reloads every tile *and rebuilds the tilemap* when a level
begins. VRAM has no room above 447: patterns end at `0x3800`, where the
tilemap starts.

---

## Verification

Everything below is asserted by scripts in `tests/`, run against the shipping
4 MB ROM with the `smstest` harness.

* `playtest.txt` — boot, throttle, steering, jump, crash, restart.
* `advance.txt` — completing a level loads the next one, with its own row
  count and palette.
* `sound.txt` — idle is silent, the engine hum comes up with the throttle,
  and the jump and crash effects fire (`psgreset` / `psgwrites` were added to
  the harness for this).
* `menu.txt` — the title screen renders, button 1 opens the grid, the cursor moves, and the chosen level starts *with its viewport
  intact* (this is what catches the menu clobbering the tilemap).
* `jump.txt` — a standstill jump rises to the reference apex (`0x3c4b`),
  returns to the deck, and **settles through the whole post-landing bounce**
  without dropping below it. The long settle window matters: see the
  compiler note below.
* `trace2.txt` — speeds come out `375, 750, 1125…`, exact multiples of the
  reference's 75/tick ramp, so the **physics is still bit-accurate** to
  `build/ref_trace`.
* `tools/sweep_levels.py` drives **every level through the level-select
  screen**: each loads with the correct row count from `ROADS.LZS`, renders
  ≥6 distinct colours, moves the video forward, drives the PSG, and
  **survives a jump and its full landing bounce**. 8/8.
* `tools/fuzz_move.c` differentially tests the engine's collision fast paths
  against the reference `sr_solid()` across all 30 roads — see below.
* `vdpsafe.txt` asserts the `disp_off` flag matches the real VDP state at
  every transition, so tile uploads can never take the unsafe path with the
  beam live — see the VDP pacing section above.
* `lag.txt` drives **level 2** — the road whose narrow deck and early pit make
  video lag read as "falling before the edge" — and fails if the picture ever
  trails the ship by 3 positions in the run-up.
* `tools/fuzz_move.c` also validates the resting fast path by replaying the
  real reference sweep and comparing the exact resulting position.
* `tools/check_staleness.py` scores the **displayed** frame against the ideal
  at every position of every level, and fails if any level averages worse
  than 1% or peaks above 5%. This is the check that would have caught the
  upload-budget bug described above; the encoder's own error metric did not.

### VDP write pacing (why there are no `UNSAFE_` writes)

devkitSMS offers two ways to push a tile into VRAM:

| | cost | correct when |
|---|---|---|
| `UNSAFE_SMS_load1Tile` | ~16 cycles/byte, a bare `outi` loop | display **off** only |
| `SMS_loadTiles` | ~29 cycles/byte, paced | **any** time |

The VDP needs a gap between accepted writes while it is fetching pattern data
for the beam. The unsafe loop does not provide one, so bytes written during
active display are **silently dropped** — there is no error, the tile is just
wrong. This engine pushes 40–160 tiles per frame and NTSC VBlank only holds
about 29 of them at unsafe speed, so most of that traffic was landing on a
live beam.

Lenient emulators accept the writes and the picture looks fine, which is why
this survived several builds. Emulicious models the VDP timing accurately (as
does real hardware) and shows the corruption.

So the uploader picks its routine from a tracked `disp_off` flag: the fast
path during level loads, when the screen is genuinely blanked, and the paced
path whenever the beam might be live. Every `SMS_displayOn/Off` in engine code
goes through `display_on()` / `display_off()` wrappers so the flag cannot
drift out of sync — `tests/vdpsafe.txt` asserts it at boot, on both menus,
during a load, in play, and across a crash-and-reload.

The paced copy is ~1.75× slower, and it is fast enough. Measured lag (how many
positions the picture trails the ship) at full throttle on level 1:

| `VRAM_BUDGET` | mean lag | max lag |
|---|---|---|
| 40 | 6.8 | 15 |
| 56 | 8.3 | 21 |
| **64** | 8.2 | 21 |
| 80 | 5.0 | 18 |

Bounded in every case — the decoder keeps up rather than falling steadily
behind. 64 matches the encoder's `BURST` cap so a burst position is never
split across two frames. The hard-resync threshold moved 24 → **40**, because
ordinary play now peaks around 21 and a threshold of 24 would have blanked the
screen mid-game.

### The black flash, and where the frame time actually goes

A later report: on Emulicious the picture would occasionally black out for a
fraction of a second and come back further down the road. That was the
`behind > N` escape hatch — blank the display, apply every pending delta at
once, unblank — firing during normal play.

Profiling the loop by counting VBlank interrupts per phase gave the real
picture, and it was not where I had been looking:

| phase | VBlanks | share |
|---|---|---|
| physics | 344 | **85%** |
| wait | 34 | 8% |
| sprite build | 14 | 3% |
| tile upload | 8 | **2%** |
| SAT copy | 0 | 0% |

The tile upload — the thing I had spent two rounds tuning — is 2% of the
frame. Physics is 85%: about 51 `is_solid_row()` probes per tick (23 from the
swept move, 28 from the two 14-probe landing-edge scans), which is what the
reference algorithm genuinely does. Building the previous ROM with the old
unsafe copy and the new paced one gave 336 vs 337 physics VBlanks, i.e. the
paced copy costs nothing measurable. **The engine has always run its main loop
at roughly 8 Hz under load; the simulation stays at the correct 36.0036 Hz
because `tick_acc` scales with elapsed frames.**

So the blackout was never a symptom of slow uploads. Two changes fix it:

* **The blank is gone.** It existed to hide tearing during a bulk catch-up at
  unsafe speed. With the paced copy there is nothing to hide, and a few stale
  cells for a fraction of a second are far less noticeable than the screen
  going black — while blanking made things worse, since a display-off catch-up
  costs a whole frame of its own.
* **The upload quota adapts to the backlog.** A fixed quota cannot bound it:
  measured on level 1, the lag went 10 → 42 → 98 → 216 positions and kept
  climbing, which would leave the ship drawn on road it passed seconds ago.
  Scaling the quota (×2, ×4, ×8, ×16 as the backlog crosses 2, 4, 8, 16
  positions) trades refresh rate for synchronisation and is self-correcting.
  Worst case across all 8 levels is now **24 positions, bounded**, typically
  under 15.

`tests/lag.txt` drives level 1 flat out for ~1200 frames and requires the ship
to have travelled *and* the picture to have kept up; with the fixed quota
restored it fails.

The honest summary: 8 Hz of picture is the cost of running real SkyRoads
collision on a Z80. Making that genuinely faster means attacking
`is_solid_row` — memoising the per-row column lookups across the 14 probes, or
hoisting the deck test out of the scan — which is a physics change and wants
its own round of differential testing against `build/ref_trace`.

### Making the physics 1.6x faster

The profile said physics was 85% of the frame. Two changes, both validated
against the reference before being written into the engine.

**1. The resting fast path.** `swept_move()` already had a "nothing to hit"
shortcut, but it deliberately excluded the single most common tick in the
game. When the ship drives along flat road it sits at exactly `y = 0x2800`
and gravity pulls the requested y to `0x27bd` — *below* the deck — every
tick. The old predicate required `ny >= 0x2800`, so it fired on **0 of 93**
sampled ticks and the engine paid ~36 `is_solid()` probes to rediscover a
foregone conclusion: z and x are taken in full, y is refined back up to
exactly `0x2800`.

The new path handles it directly, gated on the overlapped cells being plain
floor with no block geometry. It is not an approximation, and it was not
merely eyeballed: `tools/fuzz_move.c` gained a faithful transcription of the
reference `swept_move()` and now replays it on every tick, comparing the full
`(z, x, y)` outcome — **9,234 hits across all 30 levels, 0 mismatches**. In
the running engine it takes **100%** of ticks on flat road (`fp_slow = 0`).

**2. Cheaper row-base cache.** `tile_at_row()` checked `row >= lv_rows`
before consulting its cache, so every one of the 28 landing-scan probes paid
the bound test. Checking the cache first skips it — a cached row was in range
when it was stored. Two lines, ~14%.

Measured over all 8 levels, main-loop iterations in 300 emulated frames:

| | baseline | optimised |
|---|---|---|
| total | 351 | **562** |
| level 1 | 38 | 57 |
| level 4 | 44 | 86 |

**1.60x overall**, and every level covers more ground in the same wall-clock
time, which is the check that matters — an "optimisation" that kills the ship
early also posts a high iteration count. Video lag at full throttle tightened
from 4-14 positions to 4-11.

Physics remains bit-exact against `build/ref_trace`: the jump trajectory still
reads 12199, 13698, 15084, 15433, 15094, 13032 in order.

Two things did *not* work and were reverted:

* **Specialising the edge scan** into a dedicated row-local probe made it
  *slower* (50 -> 45 iterations) and pushed the ROM to 97.3%. SDCC generates
  worse code for the larger function than it does for the general one.
* **Ablation profiling by stubbing `swept_move()`** suggested an 8.4x
  headroom. That number was garbage: the stub let the ship fall through the
  road, so `end_state = 3`, `speed = 0`, and the "fast" loop was just an idle
  one. Every benchmark here now reports `vid_pos` and `end_state` alongside
  the iteration count, and a run that dies or stalls is marked INVALID.

### "It falls before the edge of the pit" (level 2)

Reported on level 2: the ship drops into a pit while the screen still shows
solid deck under it.

The physics was innocent. Traced against the reference on the same road
(`ref_trace <dir> <ticks> <accel> <jump_at> <jump_hold> <level>` gained a
level argument for this), both fall at **position 32, tick 41, x = 32768**,
and the port's `ship_z` low word is 2189 -- bit-identical to the reference's
264333. The grid confirms it is correct: at row 4 the only solid column is 2,
and the ship spans column 3.

The bug was that the *picture* was three positions behind the ship at that
moment (`vid_pos 32, shown_pos 29`). Level 2 is unusually sensitive to this:
its deck is narrow (9% of the window at spawn against 40% on level 1) and the
first pit starts only 8 positions after the deck begins, so three positions of
lag covers a large part of the visible run-up. Level 1 hides the same lag
behind a wide deck whose first hole is at position 160 -- which is why it took
a bug report to surface.

The adaptive quota only escalated above `behind > 2`, so a lag of 1-3 was
simply tolerated. Escalating from the very first position behind

```
behind > 0 -> x4     behind > 1 -> x8
behind > 3 -> x16    behind > 8 -> x32
```

holds the lag at **0-1** through the run-up (worst case 3 across all levels in
normal play, and the isolated spikes seen after a crash are the death coast,
not gameplay). Loop performance is unchanged: 565 iterations against 562, so
the tighter synchronisation costs nothing.

`vid_lag` is now exported as a global so tests can assert on the backlog
directly, and `tests/lag.txt` drives *level 2* -- the sensitive road -- and
fails if the lag reaches 3 anywhere in the run-up. Restoring the old
thresholds fails it.

Two testing notes from this round. The old `lag.txt` asserted on whatever
state frame 1368 happened to land in; once the engine got faster the ship
crashed and began its automatic reload inside that window, so the test was
reading a legitimately blanked screen mid-load and reporting five failures
that were not bugs. Assertions after a long free run must be anchored to a
live level (`end_state == 0`), never to a frame number. And the `smstest` DSL
cannot evaluate expressions -- `expect vid_pos - shown_pos < 3` silently
parses as a bad op -- which is the other reason the lag is exported as its own
global.

### A compiler bug worth knowing about

The landing bounce is `-(yvel * 5) / 10` in the original. Ported literally as

```c
ship_yvel = (s16)(-((s32)ship_yvel * 5) / 10);   /* WRONG on SDCC 4.5.0 */
```

SDCC 4.5.0 negates the 32-bit product *before* calling `__divslong` and
returns a wrong, bit-15-set result for negative operands: measured live in the
engine, an input of `-461` produced **32999** instead of **230**. The ship
"bounced" upward enormously, `ship_y` wrapped past `0x7fff`, the wrap guard
snapped it to `0`, and the `y < 0x2800` test killed the player — so the ship
**bounced once on landing and then fell through the floor**, on 11 of the 12
roads, making most levels impossible to finish.

It is written as plain 16-bit halving instead:

```c
ship_yvel = (s16)(-(ship_yvel / 2));
```

`-(x*5)/10` is identically `-(x/2)` for every `s16 x` (C truncates toward
zero; verified exhaustively over the full range), so this is the same
arithmetic with no helper call — correct *and* faster. `grav_accel` uses the
same risky shape with an always-positive operand; it is written defensively
too.

The reason this survived earlier testing: the first bounce looks perfectly
normal, and the death lands ~14 physics ticks *after* touchdown. A test that
checked a dozen frames after landing saw a healthy ship. Both `jump.txt` and
`sweep_levels.py` now run a long settle window on every road.

`make verify LEVEL=n` replays the encoded stream against the ideal render:
level 1 scores **10.8% mean pixel error** and writes a side-by-side PNG to
`shots/`. The error is the lossy delta budget, not drift — it is steady-state,
not growing.

**Frame rate.** The main loop runs ~12 Hz at full throttle, but the *simulation*
keeps the original's 36.0036 Hz tick (3 ticks per 5 frames, driven by frames
actually elapsed), so the game runs at the correct speed and only the picture
is coarse. Video catch-up is scaled to the backlog, so the road stays within
~4 positions of the ship; a large stall blanks and resyncs.

## Two collision bugs, and how they were found

The reported symptom was *"the ship falls below the floor when jumping on a
flat plane with no holes"*. It turned out to be two independent defects, and
neither was in the jump code:

**1. The ship sprite was drawn 32 pixels too low.** `0x9d - alt` in the
reference renderer is a row in the **320×200 full screen**. The encoder crops
its window at full-screen row 33 (`WIN_Y` in `tools/dump_road2.c`), but the
constant handed to the engine was `WIN_Y = 1` — the offset *inside* the
viewport. Subtracting the wrong one put the ship 32 px down, so it visibly
sank into and through the deck while `ship_y` was provably correct the whole
time. The fix adds `WIN_CROP_Y` to the generated header so the crop and the
sprite placement can never drift apart again.

**2. A collision optimisation was unsound.** The landing edge scan probes 14
steps of `0x80` to each side. An optimisation skipped all 28 probes whenever
both *extreme* probes were solid, arguing that no edge could then be in range.
That is false — a hole can sit strictly between. `tools/fuzz_move.c` runs the
reference physics over all 30 levels and re-checks the engine's fast-path
predicates against a real swept `sr_solid()`; it found the pre-test firing
2,845 times with **11 wrong answers** (level 24), and confirmed the *other*
fast path (the "nothing to hit" early-out in `swept_move`) is correct in all
11,962 cases it fires. The pre-test was removed; the harness stays, and still
prints the historical mismatch to document why.

```sh
mkdir -p build
gcc -O2 -w -o build/fuzz_move tools/fuzz_move.c ../skyroads-32x/src/core/*.c
./build/fuzz_move gamedata 30 3000
```

## Known limitations

* No dashboard HUD; fuel/oxygen are simulated and drain, but are not shown.
* The picture updates at ~12 Hz under load; it is smooth at low speed.
* No music — sound effects only.
* 8 of the 30 roads. The backdrops are what cost the rest: the 16-bit tile id
  runs out at ~10 levels for full-quality backdrops, and 8 leaves headroom.
  The encoder still handles all 30 if you re-run it with the backdrop
  dropped, or ~10 at a slightly lower upload budget.
* Progress is not saved; the level select is the way back to a given road.

## Credits

SkyRoads © 1993 Bluemoon Interactive, released as freeware. Reverse
engineering and the portable C core by **haroldo-ok** (`skyroads-32x`);
devkitSMS/SMSlib by **sverx**. This port is not affiliated with Bluemoon.
