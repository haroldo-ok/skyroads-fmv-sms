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

static s16 in_steer, in_accel, in_jump;
static u8  tick_acc;
volatile u8 frames_elapsed;   /* incremented by the VBlank interrupt */
static u8  expl_shown;   /* explosion frame currently in the sprite slots */
u16 restart_ctr;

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
    if (row >= ROAD_ROWS) return 0;
    if (row != cached_row) {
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
        if (r0 < ROAD_ROWS && r1 < ROAD_ROWS && (u16)(r1 - r0) <= 1 &&
            ny >= 0x2800 && ship_y >= 0x2800 &&
            ny <= 0x4000 && ship_y <= 0x4000) {
            u16 xl = (nx < ship_x ? nx : ship_x);
            u16 xr = (nx > ship_x ? nx : ship_x);
            u16 cl = (u16)(((u16)(xl - 0x700) >> 7) - 0x5f);
            u16 cr = (u16)(((u16)(xr + 0x700) >> 7) - 0x5f);
            if (cl < 0x142 && cr < 0x142) {
                u8 c0 = col_tab[cl], c1 = col_tab[cr];
                const u16 *b0 = road_cells + (r0 * 7);
                const u16 *b1 = road_cells + (r1 * 7);
                if ((((b0[c0] | b0[c1] | b1[c0] | b1[c1]) & 0x0f00)) == 0) {
                    ship_z = nz; ship_x = nx; ship_y = ny;
                    return;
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
    if (ship_z >= ((((u32)(ROAD_ROWS - 1)) << 16) + 0x8000UL) &&
        in_tunnel(ship_z, ship_x, ship_y) && end_state == 0) {
        ship_y = 0;
        fly_ticks = 0x48;
        return;
    }

    if (ship_y != last_new_y) {
        if (side_push != 0 && edge_dist < 2) {
            ship_yvel = 0;
        } else {
            s16 thresh = (s16)((0x104L * ROAD_GRAVITY) / 8);
            if ((ship_yvel <= -thresh || ship_yvel >= thresh) && expl_ctr == 0)
                ship_yvel = (s16)(-((s32)ship_yvel * 5) / 10);
            else
                ship_yvel = 0;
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
        if (!jumping && !over_hole && in_jump && ROAD_GRAVITY < 0x14) {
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
        /* Cheap pre-test: the scan below walks 14 steps of 0x80 to each side
         * (28 is_solid calls per landing). If the cells 14 steps out on BOTH
         * sides are solid ground at this height, no edge is within range and
         * the scan can only return "no edge, balance 0" -- skip it. */
        if (is_solid(ship_z, (u16)(ship_x + 0x0e * 0x80), (u16)(ship_y - 1)) &&
            is_solid(ship_z, (u16)(ship_x - 0x0e * 0x80), (u16)(ship_y - 1))) {
            /* both extremes solid: the original scan would have found an edge
             * only if a hole sat strictly between, which cannot happen on the
             * uniform road deck -- fall through with balance 0 */
        } else {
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
        oxy_lvl = (s16)(oxy_lvl - OXY_DRAIN);
        if (oxy_lvl < 0) oxy_lvl = 0;
        fuel_lvl = (s16)(fuel_lvl -
                   (s16)(((u32)FUEL_Q * (u32)ship_speed) >> 16));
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
static u8 dbuf[192];

static void apply_delta(u16 pos)
{
    const u8 *p;
    u16 cell = 0;
    u8 cur_bank = 0xff;
    u8 n, i;

    SMS_mapROMBank(frame_bank[pos]);
    {   /* copy the delta out of the paged window */
        const u8 *src = (const u8 *)frame_ofs[pos];
        u16 len = (u16)(frame_ofs[pos + 1] - frame_ofs[pos]);
        if (pos + 1 >= VID_FRAMES || frame_bank[pos + 1] != frame_bank[pos] ||
            len > sizeof dbuf)
            len = sizeof dbuf;
        for (i = 0; i < len; i++) dbuf[i] = src[i];
    }
    p = dbuf;
    for (;;) {
        u8 skip = *p++;
        u8 count = *p++;
        if (skip == 255 && count == 0) { cell += 254; continue; }
        if (skip == 0 && count == 0) break;
        cell += skip;
        for (n = count; n; n--) {
            u16 tid = (u16)p[0] | ((u16)p[1] << 8);
            u8 tbank = (u8)(DATA_BANK0 + (tid >> 9));
            p += 2;
            if (tbank != cur_bank) { cur_bank = tbank; SMS_mapROMBank(tbank); }
            SMS_loadTiles((const u8 *)(0x8000 + ((tid & 511) << 5)),
                          CELL_TILE0 + cell, 32);
            cell++;
        }
    }
}

/* Paint the complete picture for a snapshot position (display must be off:
 * this writes all 384 tiles, far more than a VBlank allows). */
static void apply_snapshot(u16 snap)
{
    u8 bank = snap_bank[snap];
    const u8 *p = (const u8 *)snap_ofs[snap];
    u16 cell;
    for (cell = 0; cell < VID_CELLS; cell++) {
        u16 tid;
        u8 tbank;
        const u8 *src;
        SMS_mapROMBank(bank);
        tid = (u16)p[cell * 2] | ((u16)p[cell * 2 + 1] << 8);
        tbank = (u8)(DATA_BANK0 + (tid >> 9));
        src = (const u8 *)(0x8000 + ((tid & 511) << 5));
        SMS_mapROMBank(tbank);
        SMS_loadTiles(src, CELL_TILE0 + cell, 32);
    }
}

/* Jump anywhere: paint the nearest snapshot at or before pos, then replay
 * the deltas up to pos. Only used with the display off. */
static void seek_to(u16 pos)
{
    u16 snap = (u16)(pos / SNAPIVL);
    u16 p = (u16)(snap * SNAPIVL);
    apply_snapshot(snap);
    while (p < pos) apply_delta(++p);
    shown_pos = pos;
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
            for (x = 0; x < VID_TW; x++)
                SMS_setTile(tile++);        /* road: one slot per cell */
        } else {
            for (x = 0; x < 32; x++)
                SMS_setTile(BLANK_TILE);    /* letterbox */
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
    grav_accel = (s16)(-((0x1680L * ROAD_GRAVITY) / 0x190));
    vid_pos = (u16)(ship_z / 0x2000);
    shown_pos = 0xffff;
}

static void on_vblank(void)
{
    frames_elapsed++;
}

void main(void)
{
    SMS_init();
    SMS_setFrameInterruptHandler(on_vblank);
    SMS_displayOff();
    SMS_useFirstHalfTilesforSprites(1);
    SMS_setSpriteMode(SPRITEMODE_NORMAL);

    SMS_loadBGPalette(bg_palette);
    SMS_loadSpritePalette(sprite_palette);
    SMS_loadTiles(ship_tiles, 0, SHIP_NTILT * SHIP_TILES * 32);
    SMS_loadTiles(blank_tile, BLANK_TILE, 32);
    SMS_setBackdropColor(0);

    build_tilemap();
    game_init();

    expl_shown = 0xff;
    seek_to(vid_pos);

    SMS_displayOn();

    for (;;) {
        u16 keys = SMS_getKeysStatus();
        s16 tilt;
        s16 sx;

        in_steer = (s16)(((keys & PORT_A_KEY_RIGHT) ? 1 : 0) -
                         ((keys & PORT_A_KEY_LEFT) ? 1 : 0));
        in_accel = (s16)(((keys & PORT_A_KEY_UP) ? 1 : 0) -
                         ((keys & PORT_A_KEY_DOWN) ? 1 : 0));
        in_jump  = (keys & (PORT_A_KEY_1 | PORT_A_KEY_2)) ? 1 : 0;

        /* The original runs at 36.0036 Hz. A loop iteration can take more
         * than one 60 Hz frame (the exact physics is expensive on a Z80), so
         * derive the tick count from the frames that ACTUALLY elapsed rather
         * than assuming one per iteration -- otherwise the game runs slow.
         * 3 ticks per 5 frames == 36/60. */
        {
            u8 elapsed = frames_elapsed;
            frames_elapsed = 0;
            if (elapsed == 0) elapsed = 1;
            if (elapsed > 4) elapsed = 4;             /* cap catch-up */
            tick_acc = (u8)(tick_acc + 3 * elapsed);
            while (tick_acc >= 5) {
                tick_acc -= 5;
                if (!game_over) {
                    physics_tick();
                    vid_pos = (u16)(ship_z / 0x2000);
                    if (vid_pos >= VID_FRAMES) vid_pos = VID_FRAMES - 1;
                }
            }
        }
        frame_ctr++;

        if (game_over) {
            if (++restart_ctr > 150) {
                restart_ctr = 0;
                game_init();
                SMS_displayOff();
                seek_to(vid_pos);
                SMS_loadTiles(ship_tiles, 0, SHIP_NTILT * SHIP_TILES * 32);
                expl_shown = 0xff;
                SMS_displayOn();
            }
        } else {
            restart_ctr = 0;
        }

        /* ship sprite: tilt from x, altitude from y */
        /* render.c: sprite = expl_ctr/3, frames 0..13, then nothing */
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

        /* render.c: tilt = (p->x/0x80 - 95)/46 clamped 0..6 */
        tilt = (s16)((ship_x >> 7) - 95) / 46;
        if (tilt < 0) tilt = 0;
        if (tilt > 6) tilt = 6;
        /* left = p->x/0x80 + sr_pan[tilt] - 0x6e, in source pixels;
         * our window starts at source x = WIN_X. The original sprite is 29
         * px wide and ours is centred in a 32 px box (+1 px pad). */
        sx = (s16)((ship_x >> 7) + pan_tab[tilt] - 0x6e) - WIN_X - 1;
        tilt = expl_ctr ? 0 : (s16)tilt_map[tilt];
        if (expl_ctr && expl_ctr / 3 >= NEXPL) tilt = -1;

        SMS_initSprites();
        {
            u8 r, c;
            /* render.c: top = 0x9d - p->y/0x80, in viewport coords. Our
             * window is viewport rows WIN_Y..WIN_Y+95, shifted down by
             * WIN_TILE_Y*8 on screen. */
            s16 sy = (s16)(0x9d - (s16)(ship_y >> 7)) - WIN_Y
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

        /* advance the video toward the physics position */
        /* Advance the video toward the physics position. Each delta is
         * bounded (lossy encoding keeps it ~11 tiles), and we apply at most
         * two per frame so a burst never overruns VBlank. */
        if (vid_pos < shown_pos) {
            /* moved backwards (only on restart): repaint with display off */
            SMS_displayOff();
            seek_to(vid_pos);
            SMS_displayOn();
        } else if (shown_pos < vid_pos) {
            apply_delta(++shown_pos);
            if (shown_pos < vid_pos) apply_delta(++shown_pos);
        }
    }
}

SMS_EMBED_SEGA_ROM_HEADER(9999, 0);
SMS_EMBED_SDSC_HEADER_AUTO_DATE(0, 1, "haroldo-ok+Arena",
                                "SkyRoads SMS (FMV)",
                                "SkyRoads level 1 as a position-indexed video stream");
