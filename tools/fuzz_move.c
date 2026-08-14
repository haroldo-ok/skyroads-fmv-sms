/* fuzz_move -- differential test of the SMS port's swept_move()/is_solid()
 * fast paths against the reference implementation in skyroads-32x.
 *
 * The SMS build adds two optimisations the reference does not have:
 *   1. a "nothing to hit" fast path in swept_move() that skips the sweep
 *   2. a 2-probe edge-scan pre-test before the landing edge scan
 * Either can silently diverge. This harness runs the REFERENCE physics and,
 * at every tick, re-implements the port's fast-path predicate and checks it
 * agrees with a real sr_solid() sweep over the same segment.
 *
 * Build: see `make fuzz`.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../../skyroads-32x/src/core/assets.h"
#include "../../skyroads-32x/src/core/play.h"

static const char *g_dir;
static void *io_read_file(const char *name, size_t *out_size)
{
    char path[1200], upper[64];
    size_t n = strlen(name);
    for (size_t i = 0; i <= n && i < sizeof upper; i++) {
        char c = name[i];
        upper[i] = (char)((c >= 'a' && c <= 'z') ? c - 32 : c);
    }
    for (int a = 0; a < 2; a++) {
        snprintf(path, sizeof path, "%s/%s", g_dir, a ? upper : name);
        FILE *f = fopen(path, "rb");
        if (!f) continue;
        fseek(f, 0, SEEK_END); long s = ftell(f); fseek(f, 0, SEEK_SET);
        void *b = malloc((size_t)s);
        if (fread(b, 1, (size_t)s, f) != (size_t)s) { fclose(f); free(b); return NULL; }
        fclose(f); *out_size = (size_t)s; return b;
    }
    return NULL;
}

/* --- mirror of the SMS port's col_tab -------------------------------- */
static uint8_t col_tab[0x142];
static void build_tables(void)
{
    for (int c = 0; c < 0x142; c++) {
        int v = c / 0x2e;
        col_tab[c] = (uint8_t)(v > 6 ? 6 : v);
    }
}

/* --- the port's fast-path predicate, transcribed exactly -------------- */
static int port_fastpath(const sr_play *p, uint32_t nz, uint16_t nx, uint16_t ny)
{
    uint16_t r0 = (uint16_t)(p->z >> 16), r1 = (uint16_t)(nz >> 16);
    if (!(r0 < p->road->rows && r1 < p->road->rows && (uint16_t)(r1 - r0) <= 1 &&
          ny >= 0x2800 && p->y >= 0x2800 &&
          ny <= 0x4000 && p->y <= 0x4000))
        return 0;
    uint16_t xl = (nx < p->x ? nx : p->x);
    uint16_t xr = (nx > p->x ? nx : p->x);
    uint16_t cl = (uint16_t)(((uint16_t)(xl - 0x700) >> 7) - 0x5f);
    uint16_t cr = (uint16_t)(((uint16_t)(xr + 0x700) >> 7) - 0x5f);
    if (!(cl < 0x142 && cr < 0x142)) return 0;
    uint8_t c0 = col_tab[cl], c1 = col_tab[cr];
    const uint16_t *b0 = p->road->cells + (r0 * 7);
    const uint16_t *b1 = p->road->cells + (r1 * 7);
    if (((b0[c0] | b0[c1] | b1[c0] | b1[c1]) & 0x0f00) != 0) return 0;
    return 1;
}

/* A faithful copy of skyroads-32x swept_move(), so the REST predicate can be
 * checked against the exact (z,x,y) the real sweep produces. */
static void ref_swept(sr_play *p, uint32_t nz, uint16_t nx, uint16_t ny)
{
    if (nz == p->z && nx == p->x && ny == p->y) return;
    int32_t dz = (int32_t)(nz - p->z);
    int16_t dx = (int16_t)(nx - p->x);
    int16_t dy = (int16_t)(ny - p->y);
    int si = 1;
    for (; si <= 5; si++) {
        uint32_t tz = p->z + (uint32_t)((int64_t)dz * si / 5);
        uint16_t tx = (uint16_t)(p->x + dx * si / 5);
        uint16_t ty = (uint16_t)(p->y + dy * si / 5);
        if (sr_solid(p, tz, tx, ty)) break;
    }
    int safe = si - 1;
    p->z += (uint32_t)((int64_t)dz * safe / 5);
    p->x = (uint16_t)(p->x + dx * safe / 5);
    p->y = (uint16_t)(p->y + dy * safe / 5);
    if (si > 5) return;
    for (int32_t step = 0x1000; step > 0; step /= 0x10)
        while (1) {
            int32_t rem = (int32_t)(nz - p->z);
            if (dz >= 0 ? (rem < step) : (rem > -step)) break;
            uint32_t tz = p->z + (uint32_t)(dz >= 0 ? step : -step);
            if (sr_solid(p, tz, p->x, p->y)) break;
            p->z = tz;
        }
    for (int16_t step = 0x7d; step > 0; step /= 5)
        while (1) {
            int16_t rem = (int16_t)(nx - p->x);
            if (dx >= 0 ? (rem < step) : (rem > -step)) break;
            uint16_t tx = (uint16_t)(p->x + (dx >= 0 ? step : -step));
            if (sr_solid(p, p->z, tx, p->y)) break;
            p->x = tx;
        }
    for (int16_t step = 0x7d; step > 0; step /= 5)
        while (1) {
            int16_t rem = (int16_t)(ny - p->y);
            if (dy >= 0 ? (rem < step) : (rem > -step)) break;
            uint16_t ty = (uint16_t)(p->y + (dy >= 0 ? step : -step));
            if (sr_solid(p, p->z, p->x, ty)) break;
            p->y = ty;
        }
}

/* --- proposed REST fast path -----------------------------------------
 * The dominant case by far: the ship is sitting on the deck (y == 0x2800)
 * and gravity has pulled the requested y a little BELOW the deck, while the
 * row does not change and the overlapped columns carry no block geometry.
 *
 * The full sweep always resolves this identically -- z and x advance freely,
 * y is refined back up to exactly 0x2800 -- so it can be replaced by a
 * direct assignment. This predicate says when that is provably true; the
 * checker below runs the REAL reference sweep and compares the resulting
 * (z, x, y) exactly, not just "did it hit something".
 */
static int port_restpath(const sr_play *p, uint32_t nz, uint16_t nx, uint16_t ny)
{
    uint16_t r0 = (uint16_t)(p->z >> 16), r1 = (uint16_t)(nz >> 16);
    if (p->y != 0x2800) return 0;             /* must be exactly on the deck */
    if (ny >= 0x2800) return 0;               /* must be the gravity dip */
    if ((uint16_t)(0x2800 - ny) > 0x200) return 0;  /* only a small dip */
    if (!(r0 < p->road->rows && r1 < p->road->rows &&
          (uint16_t)(r1 - r0) <= 1)) return 0;
    uint16_t xl = (nx < p->x ? nx : p->x);
    uint16_t xr = (nx > p->x ? nx : p->x);
    uint16_t cl = (uint16_t)(((uint16_t)(xl - 0x700) >> 7) - 0x5f);
    uint16_t cr = (uint16_t)(((uint16_t)(xr + 0x700) >> 7) - 0x5f);
    if (!(cl < 0x142 && cr < 0x142)) return 0;
    uint8_t c0 = col_tab[cl], c1 = col_tab[cr];
    const uint16_t *b0 = p->road->cells + (r0 * 7);
    const uint16_t *b1 = p->road->cells + (r1 * 7);
    /* every overlapped cell must be plain deck: solid floor nibble, and no
     * block geometry at all */
    uint16_t cells[4] = { b0[c0], b0[c1], b1[c0], b1[c1] };
    for (int i = 0; i < 4; i++) {
        if (cells[i] & 0x0f00) return 0;      /* block geometry -> bail */
        if (!(cells[i] & 0x000f)) return 0;   /* not solid floor -> bail */
    }
    return 1;
}

/* Does the true swept path hit anything? Dense sample of the segment. */
static int true_blocked(const sr_play *p, uint32_t nz, uint16_t nx, uint16_t ny)
{
    int32_t dz = (int32_t)(nz - p->z);
    int16_t dx = (int16_t)(nx - p->x);
    int16_t dy = (int16_t)(ny - p->y);
    const int N = 64;
    for (int i = 0; i <= N; i++) {
        uint32_t tz = p->z + (uint32_t)((int64_t)dz * i / N);
        uint16_t tx = (uint16_t)(p->x + (int32_t)dx * i / N);
        uint16_t ty = (uint16_t)(p->y + (int32_t)dy * i / N);
        if (sr_solid(p, tz, tx, ty)) return 1;
    }
    return 0;
}

int main(int argc, char **argv)
{
    g_dir = argc > 1 ? argv[1] : ".";
    int nlevels = argc > 2 ? atoi(argv[2]) : 30;
    int ticks = argc > 3 ? atoi(argv[3]) : 4000;
    static sr_assets a;
    char err[256];
    memset(&a, 0, sizeof a);
    a.io = (sr_io){ io_read_file, NULL };
    if (!sr_assets_load(&a, a.io, err, sizeof err)) { puts(err); return 1; }
    build_tables();

    long checked = 0, bad = 0, escan = 0, ebad = 0, rchecked = 0, rbad = 0;
    unsigned seed = 12345;
    for (int lvl = 1; lvl <= nlevels; lvl++) {
        static sr_road road;
        if (!sr_assets_load_road(&a, lvl, &road)) continue;
        for (int trial = 0; trial < 6; trial++) {
            static sr_play p;
            sr_play_init(&p, &road, NULL, 0);
            p.autopilot_on = 0;
            for (int t = 0; t < ticks; t++) {
                if (trial < 2) {
                    /* deterministic driving: full throttle, no jumping --
                     * this is what the player actually does, and the case
                     * the REST fast path exists for */
                    p.accel = 1;
                    p.steer = (trial == 0) ? 0 : (int16_t)((t / 60) % 3 - 1);
                    p.jumpkey = 0;
                } else {
                    seed = seed * 1103515245u + 12345u;
                    p.accel = ((seed >> 16) & 3) ? 1 : 0;
                    seed = seed * 1103515245u + 12345u;
                    p.steer = (int16_t)(((seed >> 16) % 3) - 1);
                    seed = seed * 1103515245u + 12345u;
                    p.jumpkey = ((seed >> 16) & 7) == 0;
                }

                /* snapshot, then ask: would the port's fast path fire, and
                 * would it have been correct? */
                uint32_t z0 = p.z; uint16_t x0 = p.x, y0 = p.y;
                int r = sr_play_tick(&p);
                /* reconstruct the move the tick attempted */
                uint32_t nz = p.z; uint16_t nx = p.x, ny = p.y;
                sr_play saved = p;
                p.z = z0; p.x = x0; p.y = y0;
                if (port_fastpath(&p, nz, nx, ny)) {
                    checked++;
                    if (true_blocked(&p, nz, nx, ny)) {
                        bad++;
                        if (bad <= 10)
                            printf("MISMATCH lvl%d t%d: z %lu->%lu x %u->%u "
                                   "y %u->%u  fastpath said clear, sweep hits\n",
                                   lvl, t, (unsigned long)z0, (unsigned long)nz,
                                   x0, nx, y0, ny);
                    }
                }
                /* --- REST fast path: compare the EXACT outcome --------
                 * saved.last_new_y is precisely the y that was handed to
                 * swept_move() this tick, so we can replay the real sweep
                 * from the pre-tick state and compare (z,x,y) exactly. */
                {
                    sr_play q = p;               /* pre-tick state */
                    uint32_t rz = saved.z;       /* z/x the tick asked for   */
                    uint16_t rx = saved.x;       /* (post-sweep == requested */
                    uint16_t rny = saved.last_new_y;
                    /* Only meaningful when the sweep did not clamp z or x;
                     * reconstructing those exactly needs the tick internals,
                     * so restrict the check to the resting case we care
                     * about, where the reference is known to take them. */
                    if (port_restpath(&q, rz, rx, rny)) {
                        rchecked++;
                        sr_play r = q;
                        ref_swept(&r, rz, rx, rny);
                        if (r.z != rz || r.x != rx || r.y != 0x2800) {
                            rbad++;
                            if (rbad <= 10)
                                printf("REST MISMATCH lvl%d t%d: fast(%lu,%u,%u) "
                                       "sweep(%lu,%u,%u)\n", lvl, t,
                                       (unsigned long)rz, rx, 0x2800,
                                       (unsigned long)r.z, r.x, r.y);
                        }
                    }
                }

                /* --- edge-scan pre-test check ------------------------ */
                /* HISTORICAL: src/main.c used to skip the 28-probe landing
                 * scan whenever both +-14 probes were solid, claiming the
                 * balance had to be 0. This check proves that is false, which
                 * is why the optimisation was removed. A non-zero count below
                 * is the EXPECTED result and documents the bug; it does not
                 * mean the shipping engine is wrong. */
                {
                    sr_play q = saved;
                    int both = sr_solid(&q, q.z, (uint16_t)(q.x + 0x0e*0x80),
                                        (uint16_t)(q.y - 1)) &&
                               sr_solid(&q, q.z, (uint16_t)(q.x - 0x0e*0x80),
                                        (uint16_t)(q.y - 1));
                    if (both) {
                        int bal = 0;
                        for (int i = 1; i <= 0xe; i++)
                            if (!sr_solid(&q, q.z, (uint16_t)(q.x + i*0x80),
                                          (uint16_t)(q.y - 1))) { bal++; break; }
                        for (int i = 1; i <= 0xe; i++)
                            if (!sr_solid(&q, q.z, (uint16_t)(q.x - i*0x80),
                                          (uint16_t)(q.y - 1))) { bal--; break; }
                        escan++;
                        if (bal != 0) {
                            ebad++;
                            if (ebad <= 10)
                                printf("EDGE MISMATCH lvl%d t%d: pre-test says "
                                       "balance 0, real balance %d (x=%u y=%u)\n",
                                       lvl, t, bal, q.x, q.y);
                        }
                    }
                }
                p = saved;
                if (r != SR_RES_RUNNING) break;
            }
        }
    }
    printf("swept fast path: taken %ld, incorrect %ld\n", checked, bad);
    printf("REST fast path: taken %ld, incorrect %ld\n", rchecked, rbad);
    printf("edge pre-test  : would have fired %ld times, %ld of them WRONG\n",
           escan, ebad);
    printf("                 (the pre-test is no longer in src/main.c --\n"
           "                  a non-zero count here is why it was removed)\n");
    /* Only the swept-move fast path, which IS still in the engine, gates
     * the exit status. */
    return bad ? 1 : 0;
}
