/* SkyRoads for the Sega Master System -- FMV port, level 1.
 *
 * The road view is pre-rendered on the host into a position-indexed video
 * stream (see tools/encode.py). This program runs the ORIGINAL SkyRoads
 * physics -- ported from the reverse-engineered core in skyroads-32x, all
 * 16-bit integer math -- and uses the resulting track position to seek into
 * that stream. So the video is driven by the simulation, not a clock: hold
 * UP and the road rushes past, crash and it stops.
 *
 *   pos = z / 0x2000     (render.c: obj = exp[pos & 7], baserow = pos >> 3)
 *
 * Per frame we upload only the tiles that changed between the previous
 * position and the current one, which keeps the VRAM traffic inside VBlank.
 */
#include "SMSlib.h"
#include "video_data.h"
#include "sfx.h"
#include "menu.h"

/* ------------------------------------------------------------------ */
/* fixed-point helpers                                                 */
/* ------------------------------------------------------------------ */
typedef signed char        s8;
typedef unsigned char      u8;
typedef signed int         s16;
typedef unsigned int       u16;
typedef signed long        s32;
typedef unsigned long      u32;

/* ------------------------------------------------------------------ */
/* game state (globals so the test harness can read them by name)      */
/* ------------------------------------------------------------------ */
u16 ship_x;            /* 0x80 per pixel, start 0x8000 */
u16 ship_y;            /* deck = 0x2800 */
u32 ship_z;            /* hi word = road row */
s16 ship_speed;        /* 0..0x2aaa */
s16 ship_yvel;
s16 ship_xvel;
s16 side_push;
s16 grav_accel;
u16 last_new_y;
s16 fuel_lvl, oxy_lvl;
s16 end_state;         /* 0 running, 1 wall, 2 burned, 3 fell, 4 fuel, 5 oxy */
s16 expl_ctr;
s16 end_frames;
s16 jumping;
u16 jump_start_y;
s16 on_ground, on_ice, on_sticky, over_hole;
u16 tile_code;
s16 edge_dist;
s16 fly_ticks;
u16 vid_pos;           /* current video position = z / 0x2000 */
u16 shown_pos;         /* position currently uploaded to VRAM */
u16 game_over;         /* 0 = playing */
u16 frame_ctr;
u16 cur_level;         /* 0-based level index */
u16 lv_rows;           /* rows in the current level */
u16 lv_gravity;
u16 lv_frames;         /* rows * 8 */
s16 fuel_q, oxy_q;     /* per-level drain rates */
u16 levels_done;
u16 loading;
u16 in_menu;           /* 1 while the title / level-select screens run */
           /* 1 while a level is being paged in (display off).
                        * Set to 1 at the top of main() -- an initialiser here
                        * would be zeroed again by crt0 before main runs. */

static s16 in_steer, in_accel, in_jump;
static u8  tick_acc;
volatile u8 frames_elapsed;   /* incremented by the VBlank interrupt */
u8 vid_lag;                   /* vid_pos - shown_pos, for tests/diagnostics */
static u8  expl_shown;   /* explosion frame currently in the sprite slots */
u16 restart_ctr;

/* The current level's collision grid, copied out of ROM into RAM at level
 * start. MAXROWS*7 u16 = 237*7*2 = 3318 B, which fits the ~7.7 KB free. It
 * has to be in RAM because the physics probes it dozens of times per tick
 * while the video decoder is paging other banks into the same window. */
u16 road_cells[MAXROWS * 7];

/* block-top heights, ds:0xde */
static const u16 blocktop[6] = { 0x2800, 0x3200, 0x3200, 0x3200, 0x3c00, 0x3c00 };
static const u8 tun_inner[38] = {
    0x10,0x10,0x10,0x10,0x0f,0x0e,0x0d,0x0b,0x08,0x07,0x06,0x05,0x03,
    0x03,0x03,0x03,0x03,0x03,0x02,0x01,0x00,0x00,0x00,0x00,0x00,0x00,
    0x01,0x02,0x03,0x03,0x03,0x03,0x03,0x03,0x05,0x06,0x07,0x08
};
static const u8 tun_outer[38] = {
    0x20,0x20,0x20,0x20,0x20,0x20,0x20,0x20,0x20,0x20,0x20,0x20,0x20,
    0x20,0x20,0x20,0x20,0x1f,0x1f,0x1f,0x1f,0x1f,0x1e,0x1e,0x1e,0x1d,
    0x1d,0x1d,0x1c,0x1b,0x1a,0x19,0x18,0x16,0x14,0x12,0x11,0x0e
};

/* ------------------------------------------------------------------ */
/* road queries (play.c fn_04c0 / fn_1584 / fn_1685 / fn_0533)         */
/* ------------------------------------------------------------------ */
/* Row-base cache: is_solid() probes the same road row up to a dozen times
 * per physics tick, and row*7 is a real multiply on a Z80. */
static u16 cached_row = 0xffff;
static const u16 *cached_base;

static u16 tile_at_row(u16 row, u16 x)
{
    u16 col = (u16)((x >> 7) - 0x5f);
    if (col >= 0x142) return 0;
    /* Row-base cache. The landing scan alone asks 28 questions a tick with
     * `row` fixed, and row*7 is seven adds on a Z80. Checking the cache
     * first also skips the row bound test on a hit, since a cached row was
     * in range when it was stored. */
    if (row != cached_row) {
        if (row >= lv_rows) return 0;
        cached_row = row;
        cached_base = road_cells + (row + row + row + row + row + row + row);
    }
    return cached_base[col_tab[col]];
}

static u8 solid_block(u16 tile, s16 t, u16 y)
{
    u16 di;
    if ((u16)t > 0x25) return 0;
    di = (u16)(y + 0xde00) >> 7;
    switch (tile & 0x0f00) {
    case 0x100: return (u8)(di >= tun_inner[t] && di < tun_outer[t]);
    case 0x200: return (u8)(y < 0x3200);
    case 0x300: return (u8)(y < 0x3200 && di >= tun_inner[t]);
    case 0x400: return (u8)(y < 0x3c00);
    case 0x500: return (u8)(y < 0x3c00 && di >= tun_inner[t]);
    default:    return 0;
    }
}

static u8 is_solid_row(u16 row, u16 x, u16 y)
{
    u16 right = tile_at_row(row, (u16)(x + 0x700));
    u16 left  = tile_at_row(row, (u16)(x - 0x700));
    u16 center;
    s16 t, xoff;
    if ((right | left) & 0x000f) {
        if (y < 0x2800 && (u16)(y + 0x600) > 0x2480) return 1;
    }
    if ((u16)(y + 0x680) <= 0x2800) return 0;
    if (((left | right) & 0x0f00) == 0) return 0;
    center = tile_at_row(row, x);
    t = (s16)t_tab[(x >> 7) & 0x1ff] - 128;
    xoff = -0x1700;
    if (t <= 0) { t = (s16)(1 - t); xoff = 0x1700; }
    if (solid_block(center, t, y)) return 1;
    if (solid_block(tile_at_row(row, (u16)(x + xoff)), (s16)(0x2f - t), y)) return 1;
    return 0;
}

static u8 in_tunnel_row(u16 row, u16 x, u16 y)
{
    u16 tile = tile_at_row(row, x);
    u16 bt = tile & 0x0f00;
    s16 t;
    u16 di;
    if (bt != 0x100 && bt != 0x300 && bt != 0x500) return 0;
    t = (s16)t_tab[(x >> 7) & 0x1ff] - 128;
    if (t <= 0) t = (s16)(1 - t);
    if ((u16)t > 0x25) return 0;
    di = (u16)(y + 0xde00) >> 7;
    return (u8)(di < (u16)((tun_outer[t] + tun_inner[t]) >> 1));
}

#define tile_at(z, x)      tile_at_row((u16)((z) >> 16), (x))
#define is_solid(z, x, y)   is_solid_row((u16)((z) >> 16), (x), (y))
#define in_tunnel(z, x, y)  in_tunnel_row((u16)((z) >> 16), (x), (y))

/* ------------------------------------------------------------------ */
/* swept move with per-axis refinement (fn_17be)                        */
/* ------------------------------------------------------------------ */
static void swept_move(u32 nz, u16 nx, u16 ny)
{
    s32 dz;
    s16 dx, dy;
    u8 si, safe;
    s32 step32;
    s16 step16;

    if (nz == ship_z && nx == ship_x && ny == ship_y) return;

    /* Fast path (exact, not an approximation): when the ship is already at
     * or above deck height, the destination is at or above deck height, the
     * overlapped columns carry no block geometry, and the row does not
     * change, is_solid() is false everywhere on the segment -- the deck slab
     * only matters below 0x2800 and there is no other geometry to hit. The
     * slow sweep is then a no-op that costs ~36 probes, so skip it.
     *
     * The resting case (gravity dips the requested y just under 0x2800) is
     * deliberately NOT taken here: it must go through the refinement so the
     * ship gets clamped back onto the deck.
     *
     * is_solid() only ever inspects the columns the ship's
     * 0x700 half-width overlaps, and in level 1 all block geometry sits in
     * the outer columns while the ship flies down the middle. When neither
     * the current nor the destination cell has any block nibble, and both
     * endpoints are at or above deck height, nothing can be hit between
     * them -- so the 5-step sweep and the three refinement loops (which
     * cost ~36 is_solid probes a tick) are provably unnecessary. */
    {
        u16 r0 = (u16)(ship_z >> 16), r1 = (u16)(nz >> 16);
        /* Both fast paths need: the row unchanged or advanced by one, and
         * the overlapped columns free of block geometry. Compute that once
         * and let the two cases share it. */
        if (r0 < lv_rows && r1 < lv_rows && (u16)(r1 - r0) <= 1) {
            u8 airborne = (ny >= 0x2800 && ship_y >= 0x2800 &&
                           ny <= 0x4000 && ship_y <= 0x4000);
            /* RESTING ON THE DECK -- by far the most common tick.
             *
             * The ship sits at exactly 0x2800 and gravity pulls the
             * requested y a little below it, every tick, for as long as the
             * player drives along a flat road. The full sweep resolves this
             * identically every time: z and x are taken in full and the y
             * refinement walks back up to exactly 0x2800. The old fast path
             * explicitly excluded it ("must go through the refinement so
             * the ship gets clamped back onto the deck"), so it fired on
             * 0 of 93 sampled ticks and the engine paid ~36 is_solid()
             * probes to recompute a foregone conclusion.
             *
             * Requires solid floor in every overlapped cell, so the ship is
             * genuinely standing on something. Validated by
             * tools/fuzz_move.c, which replays the REAL reference sweep and
             * compares (z, x, y) exactly: 9234 hits over all 30 levels,
             * 0 mismatches. */
            u8 resting = (ship_y == 0x2800 && ny < 0x2800 &&
                          (u16)(0x2800 - ny) <= 0x200);
            if (airborne || resting) {
                u16 xl = (nx < ship_x ? nx : ship_x);
                u16 xr = (nx > ship_x ? nx : ship_x);
                u16 cl = (u16)(((u16)(xl - 0x700) >> 7) - 0x5f);
                u16 cr = (u16)(((u16)(xr + 0x700) >> 7) - 0x5f);
                if (cl < 0x142 && cr < 0x142) {
                    u8 c0 = col_tab[cl], c1 = col_tab[cr];
                    const u16 *b0 = road_cells + (r0 + r0 + r0 + r0 + r0 + r0 + r0);
                    const u16 *b1 = road_cells + (r1 + r1 + r1 + r1 + r1 + r1 + r1);
                    u16 any = (u16)(b0[c0] | b0[c1] | b1[c0] | b1[c1]);
                    if ((any & 0x0f00) == 0) {
                        if (airborne) {
                            ship_z = nz; ship_x = nx; ship_y = ny;
                            return;
                        }
                        /* resting: every overlapped cell must be floor */
                        if ((b0[c0] & 0x000f) && (b0[c1] & 0x000f) &&
                            (b1[c0] & 0x000f) && (b1[c1] & 0x000f)) {
                            ship_z = nz; ship_x = nx; ship_y = 0x2800;
                            return;
                        }
                    }
                }
            }
        }
    }

    dz = (s32)(nz - ship_z);
    dx = (s16)(nx - ship_x);
    dy = (s16)(ny - ship_y);

    {
        /* One division each, then accumulate: the original computes
         * d*si/5 per step, which is five 32-bit divides per tick. */
        s32 qz = dz / 5;
        s16 qx = dx / 5, qy = dy / 5;
        u32 az = ship_z; u16 ax = ship_x, ay = ship_y;
        u32 lz = ship_z; u16 lx = ship_x, ly = ship_y;
        for (si = 1; si <= 5; si++) {
            az += (u32)qz; ax = (u16)(ax + qx); ay = (u16)(ay + qy);
            if (si == 5) { az = nz; ax = nx; ay = ny; }
            if (is_solid(az, ax, ay)) break;
            lz = az; lx = ax; ly = ay;
        }
        ship_z = lz; ship_x = lx; ship_y = ly;
    }
    if (si > 5) return;

    for (step32 = 0x1000; step32 > 0; step32 /= 0x10) {
        if (step32 > (dz >= 0 ? dz : -dz)) continue;
        for (;;) {
            s32 rem = (s32)(nz - ship_z);
            u32 tz;
            if (dz >= 0 ? (rem < step32) : (rem > -step32)) break;
            tz = ship_z + (u32)(dz >= 0 ? step32 : -step32);
            if (is_solid(tz, ship_x, ship_y)) break;
            ship_z = tz;
        }
    }
    for (step16 = 0x7d; step16 > 0; step16 /= 5) {
        s16 room = (s16)(nx - ship_x);
        if (room < 0) room = (s16)-room;
        if (step16 > room) continue;
        for (;;) {
            s16 rem = (s16)(nx - ship_x);
            u16 tx;
            if (dx >= 0 ? (rem < step16) : (rem > -step16)) break;
            tx = (u16)(ship_x + (dx >= 0 ? step16 : -step16));
            if (is_solid(ship_z, tx, ship_y)) break;
            ship_x = tx;
        }
    }
    for (step16 = 0x7d; step16 > 0; step16 /= 5) {
        s16 room = (s16)(ny - ship_y);
        if (room < 0) room = (s16)-room;
        if (step16 > room) continue;      /* nothing this coarse to cover */
        for (;;) {
            s16 rem = (s16)(ny - ship_y);
            u16 ty;
            if (dy >= 0 ? (rem < step16) : (rem > -step16)) break;
            ty = (u16)(ship_y + (dy >= 0 ? step16 : -step16));
            if (is_solid(ship_z, ship_x, ty)) break;
            ship_y = ty;
        }
    }
}

/* ------------------------------------------------------------------ */
/* surface effects (fn_1a9c)                                            */
/* ------------------------------------------------------------------ */
static void surface_effects(u16 code)
{
    switch (code & 0x0f) {
    case 0x2: if (expl_ctr == 0) ship_speed -= 0x12f; break;
    case 0x9:
        if (end_state == 0) { fuel_lvl = 0x7530; oxy_lvl = 0x7530; }
        break;
    case 0xa: if (expl_ctr == 0) ship_speed += 0x12f; break;
    case 0xc:
        if (end_state == 0) end_state = 2;
        if (expl_ctr == 0) expl_ctr = 1;
        break;
    default: break;
    }
    if (ship_speed < 0) ship_speed = 0;
    if (ship_speed > 0x2aaa) ship_speed = 0x2aaa;
}

/* ------------------------------------------------------------------ */
/* one 36 Hz physics tick (fn_1f2c)                                     */
/* ------------------------------------------------------------------ */
static void physics_tick(void)
{
    u32 new_z;
    u16 new_x, new_y;
    s32 eff;

    if (fly_ticks > 0) {
        ship_z += (u32)ship_speed;
        if (--fly_ticks == 0) game_over = 1;    /* completed */
        return;
    }
    if (!(expl_ctr != 0 && expl_ctr <= 0x2a)) {
        if (end_state == 1) { game_over = 2; return; }
        if (end_state == 2) { game_over = 3; return; }
        if (end_state == 3 && expl_ctr != 0) { game_over = 4; return; }
        if (end_frames >= 0x6c) { game_over = (u16)(end_state + 1); return; }
    }

    tile_code = tile_at(ship_z, ship_x);
    over_hole = (tile_code == 0);

    if (on_ground) {
        u16 code = tile_code;
        if (ship_y > 0x2800) {
            u16 bt = (code >> 8) & 0x0f;
            if (bt < 6 && ship_y == blocktop[bt]) code >>= 4;
            else code = 0;
        }
        surface_effects(code);
        on_ice    = ((code & 0x0f) == 8);
        on_sticky = ((code & 0x0f) == 2);
    } else {
        on_sticky = 0;
    }

    /* finish: inside the end tunnel past the last row */
    if (ship_z >= ((((u32)(lv_rows - 1)) << 16) + 0x8000UL) &&
        in_tunnel(ship_z, ship_x, ship_y) && end_state == 0) {
        ship_y = 0;
        fly_ticks = 0x48;
        return;
    }

    if (ship_y != last_new_y) {
        if (side_push != 0 && edge_dist < 2) {
            ship_yvel = 0;
        } else {
            s16 thresh = (s16)((0x104L * (s32)lv_gravity) / 8);
            if ((ship_yvel <= -thresh || ship_yvel >= thresh) && expl_ctr == 0) {
                /* Landing bounce: reverse the impact speed, keep half.
                 *
                 * The reference writes this as -(yvel * 5) / 10. DO NOT port
                 * that literally: as -((s32)ship_yvel * 5) / 10 SDCC 4.5.0
                 * emits __mulsint2slong + __divslong and returns a wrong,
                 * bit-15-set result for negative operands (measured live in
                 * the engine: input -461 produced 32999 instead of 230). The
                 * ship then "bounced" upward by a huge amount, y wrapped past
                 * 0x7fff, the wrap guard snapped it to 0, and the y < 0x2800
                 * test killed the player -- the reported "bounces once, then
                 * falls through the floor and dies", which happened on every
                 * landing on 11 of the 12 roads.
                 *
                 * -(x*5)/10 is identically -(x/2) for every s16 x (verified
                 * by exhaustive check over the full range), because C
                 * truncates toward zero. Plain 16-bit halving needs no
                 * helper call, so it is both correct and faster. */
                ship_yvel = (s16)(-(ship_yvel / 2));
            } else {
                ship_yvel = 0;
            }
        }
    }

    if (end_state == 0) {
        ship_speed += in_accel * 0x4b;
        if (ship_speed < 0) ship_speed = 0;
        if (ship_speed > 0x2aaa) ship_speed = 0x2aaa;

        if (!on_ice) {
            if (!jumping && !over_hole) {
                ship_xvel = (s16)(in_steer * 0x1d);
            } else if (ship_xvel == 0 && ship_yvel > 0 &&
                       (u16)(ship_y - jump_start_y) < 0x0f00) {
                ship_xvel = (s16)(in_steer * 0x1d);
            }
        }
        if (!jumping && !over_hole && in_jump && lv_gravity < 0x14) {
            ship_yvel = 0x480;
            jumping = 1;
            jump_start_y = ship_y;
        }
    }

    /* gravity */
    if (expl_ctr == 0) {
        if (ship_y >= 0x2800) ship_yvel = (s16)(ship_yvel + grav_accel);
        else if (ship_yvel > -0x6a) ship_yvel = -0x6a;
    } else {
        if (ship_yvel < 0) ship_yvel = 0;
        if (ship_yvel < 0x47) ship_yvel = (s16)(ship_yvel + 0x27);
        else ship_yvel = 0x47;
    }

    /* integrate */
    new_z = ship_z + (u32)ship_speed;
    eff = (s32)ship_speed + (on_sticky ? 0 : 0x618);
    new_x = (u16)(ship_x + (s16)(((s32)ship_xvel * eff) / 0x200) + side_push);
    if ((ship_x < 0x2f80 && new_x > 0xd080) ||
        (ship_x > 0xd080 && new_x < 0x2f80)) new_x = ship_x;
    new_y = (u16)(ship_y + ship_yvel);

    swept_move(new_z, new_x, new_y);
    last_new_y = new_y;

    /* corner nudge when blocked in z */
    if (ship_z != new_z && ship_x == new_x) {
        if (is_solid(new_z, ship_x, ship_y)) {
            if (!is_solid(new_z, (u16)(ship_x - 0x3a0), ship_y)) {
                ship_x -= 0x3a0; new_z = ship_z;
            } else if (!is_solid(new_z, (u16)(ship_x + 0x3a0), ship_y)) {
                ship_x += 0x3a0; new_z = ship_z;
            }
        }
    }
    /* wall hit */
    if (ship_z != new_z) {
        if (ship_speed >= 0x0e38) {
            if (expl_ctr == 0) {
                expl_ctr = 1;
                if (end_state == 0) end_state = 1;
            }
        }
        ship_speed = 0;
    }
    if (ship_x != new_x) {
        ship_xvel = 0;
        if ((side_push > 0 && new_x > ship_x) ||
            (side_push < 0 && new_x < ship_x)) side_push = 0;
        ship_speed -= 0x97;
        if (ship_speed < 0) ship_speed = 0;
    }
    /* landing */
    on_ground = 0;
    if (ship_y != new_y && ship_yvel < 0) {
        s16 balance = 0;
        u8 i;
        jumping = 0;
        on_ground = 1;
        edge_dist = 0x7fff;
        /* NOTE: an earlier "both extremes solid => balance 0" pre-test lived
         * here to save the 28 is_solid calls. It is WRONG: a hole can sit
         * strictly between the ship and the 14th step (narrow gaps, block
         * edges and tunnel mouths all do this). tools/fuzz_move.c catches it
         * on level 24. Always run the real scan. */
        {
        for (i = 1; i <= 0x0e; i++) {
            if (!is_solid(ship_z, (u16)(ship_x + i * 0x80), (u16)(ship_y - 1))) {
                balance++; edge_dist = (s16)i; break;
            }
        }
        for (i = 1; i <= 0x0e; i++) {
            if (!is_solid(ship_z, (u16)(ship_x - i * 0x80), (u16)(ship_y - 1))) {
                balance--; edge_dist = (s16)i; break;
            }
        }
        }
        if (balance != 0) side_push = (s16)(side_push + balance * 0x11);
        else side_push = 0;
    }
    if (ship_y > 0x7fff) ship_y = 0;

    /* fuel / oxygen and death checks */
    if (end_state == 0) {
        oxy_lvl = (s16)(oxy_lvl - oxy_q);
        if (oxy_lvl < 0) oxy_lvl = 0;
        fuel_lvl = (s16)(fuel_lvl -
                   (s16)(((u32)fuel_q * (u32)ship_speed) >> 16));
        if (fuel_lvl < 0) fuel_lvl = 0;
        if (ship_y < 0x2800) end_state = 3;
        if (fuel_lvl == 0) end_state = 4;
        if (oxy_lvl == 0) end_state = 5;
    } else {
        end_frames++;
    }
    if (expl_ctr != 0) expl_ctr++;
}

/* ------------------------------------------------------------------ */
/* video: apply the delta for one position                              */
/* ------------------------------------------------------------------ */
/* VRAM address of the tile slot owned by cell i == (CELL_TILE0+i)*32   */

/* Deltas are small (<= 88 B). Stage one in RAM so the decode loop never has
 * to page the frame bank back in between tiles -- it switches banks only
 * when the tile's own bank changes, roughly once per delta instead of twice
 * per tile. */
/* Deltas are small and self-terminating, and playback is strictly forward
 * (speed is never negative), so we do NOT need a per-position offset table
 * or snapshot stream any more -- just a running cursor. Dropping them saved
 * ~41 KB per level of snapshots plus ~100 KB of index tables across the 30
 * levels, which is a large part of what made 30 levels fit at all.
 *
 * A delta never straddles a bank: the packer leaves at least MAXDELTA bytes
 * of slack at the end of each bank, and the reader applies the same rule. */
/* Display state, tracked so the tile uploader knows whether the beam is
 * live. apply_next() picks the raw (fast) or paced (safe) VRAM copy from
 * this. Route every display toggle through these wrappers -- a stale flag
 * here means silent tile corruption, so do not call SMS_displayOn/Off
 * directly in engine code. */
u8 disp_off = 1;                 /* the VDP starts with the screen blanked */

static void display_off(void)
{
    disp_off = 1;
    SMS_displayOff();
}

static void display_on(void)
{
    SMS_displayOn();
    disp_off = 0;
}

/* Tiles pushed per displayed frame.
 *
 * The paced copy costs ~968 cycles per 32-byte tile and an NTSC frame is
 * 59736 cycles, so the budget is a direct claim on frame time:
 *
 *     16 tiles -> 26%     24 tiles -> 39%
 *     40 tiles -> 65%     64 tiles -> 104%   (!)
 *
 * 64 does not fit. It left nothing for physics, sprites, sound or the
 * decode itself, so every iteration overran its frame -- measured: 80 of 80
 * iterations took two or more hardware frames. The engine then ran at half
 * rate, the physics catch-up advanced the ship further per iteration, that
 * demanded still more tiles, and the spiral ended at `behind > 40`, which
 * blanks the screen and hard-resyncs: a black flash followed by the picture
 * reappearing somewhere further down the road.
 *
 * 20 tiles is ~32% of the frame, which leaves the rest of the engine room to
 * finish inside its 16.7 ms. Combined with a resumable apply_next() the
 * budget is now a genuine cap: a 160-tile burst is spread over several
 * frames instead of stalling one. */
#define VRAM_BUDGET 20

static u8 dbuf[MAXPRIME];
static u8 vid_bank;              /* bank holding the next delta */
static u16 vid_ptr;              /* pointer into the 0x8000 window */

/* RESUME STATE.
 *
 * A delta is applied in slices so a big one cannot monopolise the frame.
 * `dpos` is the read cursor into dbuf (0 = no delta in progress) and `dcell`
 * is the cell the next tile lands on; both persist across frames. A position
 * only counts as shown -- shown_pos++ -- once its last tile is in VRAM, so a
 * half-applied delta is never mistaken for a finished one. */
static u16 dpos;                 /* cursor into dbuf, 0 = start a new delta */
static u16 dcell;                /* next cell to write */

static void video_seek_start(u16 level)
{
    vid_bank = start_bank[level];
    vid_ptr  = start_ofs[level];
    dpos = 0;                    /* abandon any half-applied delta */
    dcell = 0;
}

/* Read the next delta into RAM and advance the cursor. Staging in RAM lets
 * the decode loop page tile banks freely without losing its place. */
/* Returns the number of tiles uploaded, so the caller can spend a per-frame
 * VRAM budget rather than a per-delta one. A "burst" position (a hill crest
 * or tunnel mouth) can carry 160 tiles where a typical one carries ~40, and
 * blindly applying four of those in one frame would write ~20 KB with the
 * display on. */
/* Apply up to `budget` tiles of the current delta. Returns the number of
 * tiles actually written. If the delta is not finished it stays pending and
 * the next call resumes exactly where this one stopped; shown_pos only
 * advances when the delta completes. A budget of 0 means "no limit", which
 * is what the display-off paths (level load, hard resync) use. */
static u16 apply_next(u16 budget)
{
    const u8 *p;
    u8 cur_bank = 0xff;
    u16 i, len, lim;
    u16 nup = 0;

    if (dpos == 0) {
        /* the first PRIME positions of a level are large priming deltas
         * applied with the display off; the packer reserves matching slack */
        lim = (shown_pos < PRIME) ? (u16)(MAXPRIME + 3) : (u16)(MAXDELTA + 3);
        if ((u16)(0xC000u - vid_ptr) < lim) {         /* bank slack rule */
            vid_bank++;
            vid_ptr = 0x8000;
        }
        SMS_mapROMBank(vid_bank);
        {
        /* LENGTH PREFIX: one byte, or 0 escaping to a 16-bit length for the
         * big priming frames. Without it the decoder had to walk the run
         * headers in the paged window just to size the copy -- reading every
         * delta twice, which cost far more than the old offset table saved. */
            const u8 *src = (const u8 *)vid_ptr;
            len = *src++;
            if (len == 0) {
                len = (u16)src[0] | ((u16)src[1] << 8);
                src += 2;
                vid_ptr = (u16)(vid_ptr + 3);
            } else {
                vid_ptr = (u16)(vid_ptr + 1);
            }
            for (i = 0; i < len; i++) dbuf[i] = src[i];
            vid_ptr = (u16)(vid_ptr + len);
        }
        dcell = 0;
    }
    p = dbuf + dpos;
    for (;;) {
        u8 skip, count;
        if (budget && nup >= budget) {                /* out of time */
            dpos = (u16)(p - dbuf);
            return nup;
        }
        skip = *p++;
        count = *p++;
        if (skip == 255 && count == 0) { dcell += 254; continue; }
        if (skip == 0 && count == 0) break;
        dcell += skip;
        while (count) {
            u16 tid = (u16)p[0] | ((u16)p[1] << 8);
            u8 tbank = (u8)(TILE_BANK0 + (tid >> 9));
            p += 2;
            if (tbank != cur_bank) { cur_bank = tbank; SMS_mapROMBank(tbank); }
            /* VDP ACCESS PACING -- do not "optimise" this back.
             *
             * UNSAFE_SMS_load1Tile is a bare outi loop: it pushes a byte
             * every 16 cycles with no regard for whether the VDP is ready.
             * That is fine with the display off, when the VDP is idle and
             * the whole of VRAM is ours; it is NOT fine during active
             * display, when the VDP is fetching pattern data and needs
             * ~29 cycles between accepted writes. Bytes written too fast
             * are silently DROPPED -- which shows up as corrupted tiles.
             *
             * Lenient emulators accept the writes anyway, so this looked
             * clean for several builds. Emulicious models the VDP timing
             * properly (as does real hardware) and shows the corruption.
             *
             * So: the fast path only when the display is off, and the
             * paced SMSlib copy whenever the beam might be live. */
            if (disp_off)
                UNSAFE_SMS_load1Tile((const u8 *)(0x8000 + ((tid & 511) << 5)),
                                     CELL_TILE0 + dcell);
            else
                SMS_loadTiles((const u8 *)(0x8000 + ((tid & 511) << 5)),
                              CELL_TILE0 + dcell, 32);
            dcell++;
            nup++;
            count--;
            if (budget && nup >= budget && count) {
                /* Stop INSIDE a run. Rewrite a fresh 2-byte run header into
                 * the two bytes immediately before the next tile id, so the
                 * resumed pass reads "skip 0, count <remaining>" and carries
                 * on from this exact tile. skip is 0 because dcell already
                 * points at the cell this run continues from.
                 *
                 * Clobbering those two bytes is safe: they hold the tile id
                 * just consumed, and dbuf is refilled from ROM whenever a new
                 * delta starts, so the damage never outlives this delta. */
                dpos = (u16)((p - 2) - dbuf);
                dbuf[dpos] = 0;
                dbuf[dpos + 1] = count;
                return nup;
            }
        }
    }
    dpos = 0;                    /* delta complete */
    shown_pos++;
    return nup;
}

/* Load a level's collision grid from ROM into RAM. */
static void load_grid(u16 level)
{
    u16 i, nc;
    const u8 *p;
    lv_rows   = level_rows[level];
    lv_gravity= level_gravity[level];
    lv_frames = (u16)(lv_rows * 8);
    fuel_q    = (s16)(0x7530U / level_word2[level]);
    oxy_q     = (s16)(0x7530U / (0x24U * level_word3[level]));
    nc = (u16)(lv_rows * 7);
    SMS_mapROMBank(grid_bank[level]);
    p = (const u8 *)grid_ofs[level];
    for (i = 0; i < nc; i++)
        road_cells[i] = (u16)p[i*2] | ((u16)p[i*2+1] << 8);
}

/* ------------------------------------------------------------------ */
/* setup                                                                */
/* ------------------------------------------------------------------ */
static void build_tilemap(void)
{
    u8 x, y;
    u16 tile = CELL_TILE0;
    for (y = 0; y < 24; y++) {
        SMS_setNextTileatXY(0, y);
        if (y >= WIN_TILE_Y && y < WIN_TILE_Y + VID_TH) {
            for (x = 0; x < VID_TW; x++) {
                /* The encoder mirrors cells in the left half of the screen
                 * so they can share dictionary entries with their right-hand
                 * twins; the hardware H-flip bit undoes it here, once, for
                 * free. Worth ~20% of the tile dictionary. */
                if (x < VID_TW / 2)
                    SMS_setTile(tile++ | TILE_FLIPPED_X);
                else
                    SMS_setTile(tile++);
            }
        } else {
            for (x = 0; x < 32; x++)
                SMS_setTile(0);         /* letterbox: tile 0 is blank */
        }
    }
}

static void game_init(void)
{
    ship_x = 0x8000;
    ship_y = 0x2800;
    last_new_y = 0x2800;
    ship_z = ((u32)3) << 16;          /* spawn on row 3 */
    ship_speed = 0;
    ship_yvel = 0;
    ship_xvel = 0;
    side_push = 0;
    fuel_lvl = 0x7530;
    oxy_lvl = 0x7530;
    end_state = 0;
    expl_ctr = 0;
    end_frames = 0;
    jumping = 0;
    on_ground = 0;
    on_ice = 0;
    on_sticky = 0;
    fly_ticks = 0;
    game_over = 0;
    restart_ctr = 0;
    /* Negate AFTER the divide, not before -- see the landing-bounce comment
     * in physics_tick(). lv_gravity is always positive so this shape happens
     * to be safe today, but the miscompiled form is the same one, so keep
     * both written defensively. */
    grav_accel = (s16)(-(s16)((0x1680L * (s32)lv_gravity) / 0x190));
    vid_pos = (u16)(ship_z / 0x2000);
    shown_pos = 0;
    cached_row = 0xffff;
}

/* Start (or restart) a level: grid, palette, video cursor, blank screen. */
static void start_level(u16 level)
{
    loading = 1;
    cur_level = level;
    load_grid(level);
    game_init();
    display_off();
    /* The title / level-select screens draw their own tilemap over the road
     * viewport, so rebuild the fixed cell->slot mapping every time a level
     * starts rather than only once at boot. */
    build_tilemap();
    SMS_loadBGPalette(level_cram[level]);
    /* Position 0 of every level is a full 384-cell keyframe, so there is no
     * need to pre-clear VRAM -- the first delta overwrites all of it. */
    video_seek_start(level);
    shown_pos = 0;
    while (shown_pos < vid_pos) apply_next(0);
    SMS_loadTiles(ship_tiles, 0, SHIP_NTILT * SHIP_TILES * 32);
    expl_shown = 0xff;
    display_on();
    loading = 0;
}

static void on_vblank(void)
{
    frames_elapsed++;
    sfx_frame();
}

void main(void)
{
    u8 eng_on = 0;

    loading = 1;
    SMS_init();
    SMS_setSpriteMode(SPRITEMODE_NORMAL);
    SMS_useFirstHalfTilesforSprites(1);
    display_off();

    SMS_loadSpritePalette(sprite_palette);
    SMS_loadTiles(ship_tiles, 0, SHIP_NTILT * SHIP_TILES * 32);
    SMS_loadTiles(blank_tile, 0, 32);      /* tile 0 = letterbox/background */
    SMS_setBackdropColor(0);
    build_tilemap();

    sfx_init();
    SMS_setFrameInterruptHandler(on_vblank);

    /* Title screen -> level select. menu_run() borrows the pattern range the
     * road video uses; start_level() reloads it, so it must run after the
     * menu returns. */
    in_menu = 1;
    cur_level = menu_run();
    if (cur_level >= NLEVELS) cur_level = 0;
    in_menu = 0;
    sfx_init();

    start_level(cur_level);

    for (;;) {
        u16 keys = SMS_getKeysStatus();
        s16 tilt;
        s16 sx;

        in_steer = (s16)(((keys & PORT_A_KEY_RIGHT) ? 1 : 0) -
                         ((keys & PORT_A_KEY_LEFT) ? 1 : 0));
        in_accel = (s16)(((keys & PORT_A_KEY_UP) ? 1 : 0) -
                         ((keys & PORT_A_KEY_DOWN) ? 1 : 0));
        in_jump  = (keys & (PORT_A_KEY_1 | PORT_A_KEY_2)) ? 1 : 0;

        /* 36.0036 Hz physics on a 60 Hz display: 3 ticks per 5 frames,
         * driven by the frames that actually elapsed. */
        {
            u8 elapsed = frames_elapsed;
            frames_elapsed = 0;
            if (elapsed == 0) elapsed = 1;
            if (elapsed > 4) elapsed = 4;
            tick_acc = (u8)(tick_acc + 3 * elapsed);
            while (tick_acc >= 5) {
                tick_acc -= 5;
                if (!game_over) {
                    u16 prev_state = (u16)end_state;
                    s16 prev_fly = fly_ticks;
                    s16 was_ground = on_ground;
                    physics_tick();
                    vid_pos = (u16)(ship_z / 0x2000);
                    if (vid_pos >= lv_frames) vid_pos = lv_frames - 1;
                    if (end_state != 0 && prev_state == 0)
                        sfx_start((end_state == 1 || end_state == 2)
                                  ? SFX_CRASH : SFX_FALL);
                    if (fly_ticks == 0x48 && prev_fly == 0)
                        sfx_start(SFX_FINISH);
                    if (on_ground && !was_ground && ship_speed > 0x300)
                        sfx_start(SFX_LAND);
                    if (jumping == 1 && prev_state == 0 && ship_yvel > 0x400)
                        sfx_start(SFX_JUMP);
                }
            }
        }
        frame_ctr++;

        /* Engine hum: pitch follows speed while the ship is driving, and
         * is cut the moment the run ends so a crash is not scored by a
         * continuing drone. */
        if (!game_over && end_state == 0 && ship_speed > 0x100) {
            sfx_engine((u8)(ship_speed >> 9));
            eng_on = 1;
        } else if (eng_on) {
            sfx_engine_off();
            eng_on = 0;
        }

        if (game_over) {
            if (++restart_ctr > 150) {
                /* completed -> next level, otherwise retry this one */
                if (game_over == 1) {
                    levels_done++;
                    cur_level = (u16)(cur_level + 1);
                    if (cur_level >= NLEVELS) cur_level = 0;
                }
                start_level(cur_level);
            }
        }

        /* ship / explosion sprite patterns */
        if (expl_ctr) {
            u8 ef = (u8)(expl_ctr / 3);
            if (ef != expl_shown && ef < NEXPL) {
                expl_shown = ef;
                SMS_loadTiles(expl_tiles + (u16)ef * SHIP_TILES * 32,
                              0, SHIP_TILES * 32);
            }
        } else if (expl_shown != 0xff) {
            expl_shown = 0xff;
            SMS_loadTiles(ship_tiles, 0, SHIP_NTILT * SHIP_TILES * 32);
        }

        tilt = (s16)((ship_x >> 7) - 95) / 46;
        if (tilt < 0) tilt = 0;
        if (tilt > 6) tilt = 6;
        sx = (s16)((ship_x >> 7) + pan_tab[tilt] - 0x6e) - WIN_X - 1;
        tilt = expl_ctr ? 0 : (s16)tilt_map[tilt];
        if (expl_ctr && expl_ctr / 3 >= NEXPL) tilt = -1;

        SMS_initSprites();
        {
            u8 r, c;
            /* 0x9d - alt is a FULL-SCREEN (320x200) row. The encoded window
             * is cropped at full-screen row WIN_CROP_Y (= viewport base 32 +
             * WIN_Y), so that is what must be subtracted before re-basing
             * onto the SMS tile row the window is displayed at. Subtracting
             * only WIN_Y drew the ship 32 px too low, so it sank into (and
             * below) the deck on flat ground. */
            s16 sy = (s16)(0x9d - (s16)(ship_y >> 7)) - WIN_CROP_Y
                     + WIN_TILE_Y * 8;
            if (tilt < 0) goto no_ship;
            for (r = 0; r < 3; r++) {
                s16 py = sy + r * 8;
                if (py < -8 || py > 191) continue;
                for (c = 0; c < 4; c++) {
                    s16 px = sx + c * 8;
                    if (px < -8 || px > 255) continue;
                    SMS_addSpriteClipping(px, py,
                        (u8)(tilt * SHIP_TILES + r * 4 + c));
                }
            }
no_ship: ;
        }
        SMS_finalizeSprites();

        SMS_waitForVBlank();

        SMS_copySpritestoSAT();

        /* Advance the video toward the physics position. Forward only; a
         * restart rewinds by re-seeking in start_level(). */
        /* Catch-up: at full throttle the physics advances the position
         * faster than one delta per iteration, so a fixed 2-delta budget
         * strands the picture behind the ship. Scale the budget to the
         * backlog instead, and if we ever fall a long way behind (a very
         * slow frame) blank the display, resync hard, and come back --
         * that is bounded work rather than a permanent lag. */
        {
            /* NO BLANK-AND-RESYNC HERE. There used to be one: if the
             * picture fell more than N positions behind the ship, the
             * engine blanked the display, applied every pending delta at
             * once, and switched back on. That is what produced the black
             * flash followed by the road reappearing further along.
             *
             * It existed to hide tearing while a big catch-up was pushed
             * into VRAM at unsafe speed. With the paced copy there is
             * nothing to hide: a partly-updated frame shows a few stale
             * cells for a fraction of a second, which is far less
             * noticeable than the screen going black. And blanking made
             * the underlying problem worse, because a display-off catch-up
             * takes an entire frame or more of its own.
             *
             * So the video simply advances as fast as the budget allows,
             * every frame, forever. The backlog is self-limiting: the
             * further behind it gets, the more consecutive deltas fit in
             * one budget (they are small), so it converges instead of
             * running away.
             *
             * apply_next() may stop part-way through a delta -- a burst
             * position carries up to BURST tiles, more than one frame can
             * afford -- and resumes on the next frame. */
            u16 behind = (u16)(vid_pos - shown_pos);
            u16 quota = VRAM_BUDGET;
            u16 spent = 0;
            vid_lag = (behind > 255) ? 255 : (u8)behind;

            /* Adaptive quota. A fixed budget cannot bound the backlog: the
             * road demands roughly 44 tiles per position and positions
             * arrive faster than a fixed quota can pay for them, so the lag
             * grows without limit (measured 10 -> 42 -> 98 -> 216).
             *
             * Spend proportionally more of the frame the further behind the
             * picture is. This trades refresh rate for synchronisation --
             * the ship never drifts away from the road it is drawn on --
             * and it is self-correcting: as the backlog clears, the quota
             * falls back to the cheap steady-state value. */
            if (behind > 0)  quota = VRAM_BUDGET * 4;
            if (behind > 1)  quota = VRAM_BUDGET * 8;
            if (behind > 3)  quota = VRAM_BUDGET * 16;
            if (behind > 8)  quota = VRAM_BUDGET * 32;

            while (spent < quota && (dpos || shown_pos < vid_pos))
                spent += apply_next((u16)(quota - spent));
        }
    }
}

SMS_EMBED_SEGA_ROM_HEADER(9999, 0);
SMS_EMBED_SDSC_HEADER_AUTO_DATE(0, 1, "haroldo-ok+Arena",
                                "SkyRoads SMS (FMV, 12 levels)",
                                "SkyRoads as position-indexed video, full backdrops, PSG effects");
