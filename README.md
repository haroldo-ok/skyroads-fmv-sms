# SkyRoads for the Sega Master System — FMV port (level 1)

A port of Bluemoon Interactive's **SkyRoads** (DOS, 1993) to the Sega Master
System, where the road is a **pre-rendered, position-indexed video stream**
rather than a runtime 3D renderer — but the game stays *playable*.

* Source of the engine/formats: [haroldo-ok/skyroads-32x](https://github.com/haroldo-ok/skyroads-32x)
* SMS toolchain/skill: [haroldo-ok/sega-master-system-skill-for-claude](https://github.com/haroldo-ok/sega-master-system-skill-for-claude)

Output ROM: **`release/skyroads.sms`** (512 KB, Sega mapper).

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
finite set of pictures indexed by `pos` — 440 of them for level 1 — and those
can be rendered offline on the host.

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

## Encoding the video

`tools/dump_road.c` links the **real** reverse-engineered engine, suppresses
the ship (`expl_ctr = 42` ⇒ sprite index ≥ 14 ⇒ nothing drawn) and dumps all
440 road frames. `tools/encode.py` then turns them into SMS data.

Three structural facts make it fit:

| Observation | Consequence |
| --- | --- |
| The road view uses only **27 distinct colours** (2 bits/channel); the top 16 cover **97.7 %** of pixels | one BG palette, no dithering needed |
| `sr_render_frame()` memcpy's a static backdrop and paints polygons over it | only cells the road touches ever change |
| Flat-shaded polygons ⇒ neighbouring frames share most 8×8 cells | a 6 805-tile dictionary covers the level |

**Layout.** A 256×96 window (32×12 = 384 cells) over the road; the rest of the
screen is letterboxed. Every cell owns **one fixed VRAM tile slot**, so the
tilemap is written once at startup and *never touched again* — a frame update
carries only tile pixels, the cheapest possible work on a Z80.

**VRAM budget** (448 slots is the hard limit):

```
   0.. 59   ship sprite patterns (5 lean frames × 12 tiles), also reused
            for the 14 explosion frames, uploaded on demand
      60    blank tile (letterbox)
  64..447   384 road cells, one private slot each
```
Sprites are pointed at the first half of tile memory
(`SMS_useFirstHalfTilesforSprites`) so they cannot collide with road tiles.

**Two streams, because they have different jobs:**

* **Deltas** (played every frame) — run-length list of `(skip, count, tile…)`
  for the cells that changed since the previous position.
* **Snapshots** (every 8 positions) — the full 384-cell state, used *only*
  when seeking with the display off (boot, restart). Keeping these out of the
  delta stream is what stops a 384-tile spike from ever landing mid-game.

Two lossy controls keep every frame inside the VBlank window:

* `THRESH = 8` — skip a cell whose new tile differs in ≤ 8 of 64 pixels.
  Invisible at 2 bits/channel.
* `MAXUPD = 22` — hard cap on tiles per position. Overflow is deferred to the
  following positions, so the picture always converges.

Result: **mean 15.8, max 22 tiles per position** (~50 bytes/frame), versus a
VBlank budget of roughly 24 tile-writes. Verified by `tools/verify_encode.py`,
which replays the encoded stream and compares against the ideal frames:

```
pixel error vs ideal: mean 1.67%  p95 5.94%  max 9.98%
```

---

## Porting the physics

`src/main.c` is a 1:1 port of `sr_play_tick()` (`fn_1f2c`) — swept collision
with per-axis refinement, block/tunnel profiles, sticky/ice/boost/burning
surfaces, jump, edge balance, fuel and oxygen. All 16-bit integer maths, no
float, no division by non-powers-of-two in the hot path.

Z80-specific changes that **preserve the exact results**:

* `col_tab[]` / `t_tab[]` replace the `/0x2e` and `%0x2e` in `sr_tile_at()`
  and `sr_solid()` (`t_tab` is biased by +128 so it stays an unsigned byte).
* Row-base caching: `is_solid()` hits the same road row repeatedly, and
  `row*7` is a real multiply on a Z80.
* `tile_at_row()`/`is_solid_row()` take the **16-bit row**, not the 32-bit
  `z` — passing 32-bit args on every probe was costing ~20 % of the frame.
* The landing edge-scan (28 probes/landing) gets an early-out when the ground
  14 steps out is solid on both sides.

Verified tick-for-tick against the reference core (`tools/ref_trace.c`, which
links the original engine): speed rises in exact 75/tick steps, `y` stays
pinned at `0x2800` on the deck, and the ship falls into the row-20 gap in both.

**Timing.** The original runs at 36.0036 Hz. A loop iteration can exceed one
60 Hz frame, so physics is driven by frames that *actually* elapsed (counted
in the VBlank interrupt) at 3 ticks per 5 frames — wall-clock speed stays
right even when the renderer misses a frame.

---

## Build & test

```sh
# toolchain (SDCC ≥ 4.2 + devkitSMS + smstest)
bash ../sega-master-system-skill-for-claude/skills/sega-master-system-devkitsms/scripts/setup_toolchain.sh
export PATH="$HOME/sdcc/bin:$HOME/.devkitsms/bin:$PATH"

# regenerate the video from the freeware data files (gamedata/)
gcc -O2 -o build/dump_road tools/dump_road.c ../skyroads-32x/src/core/*.c
./build/dump_road gamedata 1 data/road1.raw
python3 tools/encode.py

make            # -> release/skyroads.sms
make playtest   # headless emulator + assertions
```

`gamedata/` holds the **freeware** SkyRoads data files (`ROADS.LZS`,
`TREKDAT.LZS`, `WORLD0.LZS`, `CARS.LZS`, …). They are Bluemoon's; the readme
in the retail archive grants reverse-engineering and modification.

## Controls

| Button | Action |
| --- | --- |
| D-pad Up / Down | Accelerate / brake |
| D-pad Left / Right | Steer |
| Button 1 or 2 | Jump |

Dying (wall, fall, burn, out of fuel/oxygen) replays the explosion and
restarts level 1 after ~2.5 s.

## Status

Done: level 1 road video, exact physics, ship with 5 lean frames, explosion,
crash/fall/finish detection, restart.

Not yet: dashboard HUD (fuel/oxygen/speed gauges), PSG music, the other 29
levels, the menus. The encoder is level-agnostic — `dump_road <dir> <n>`
already takes a level number; more levels are a ROM-size question
(≈290 KB of tiles per level at this window size).

## Credits

* **Bluemoon Interactive** — SkyRoads (1993). All game content is theirs.
* Reverse-engineered engine & formats: `haroldo-ok/skyroads-32x`
  (port by Ammaar Reshi and Claude).
* devkitSMS (SMSlib/PSGlib) by **sverx**; `smstest` harness and SMS skill by
  **Haroldo-OK**.

## What's in the source archive

`skyroads-sms-src.zip` (289 KB) is self-contained: unzip, run `make`, and you
get a byte-identical `release/skyroads.sms` (md5 `364aa199…`, checksum `0x4e17`).

Included: `src/`, `tools/`, `tests/`, `Makefile`, `gen/` (the pre-encoded video —
`video_data.c` + `bank_data.bin`), the built ROM + `.noi` symbols, the small
level-1 inputs (`data/*.grid`, `*.pal`, `*.cars`), screenshots and the demo GIF.

Deliberately **excluded**, because they are large and fully regenerable:

| Path | Size | How to get it back |
|---|---|---|
| `gamedata/` | ~1 MB | `bash tools/fetch_gamedata.sh` |
| `data/road1.raw` | 27 MB | `make video` (renders all 440 frames) |
| `data/q_*.npy` | 15 MB | quantiser caches, rebuilt by `tools/encode.py` |

`gamedata/` is Bluemoon's freeware release; the archive doesn't redistribute it,
matching upstream skyroads-32x's policy. Re-encoding also needs the reference
core checked out next to this directory (override with `make video SR=/path/to/skyroads-32x`).
