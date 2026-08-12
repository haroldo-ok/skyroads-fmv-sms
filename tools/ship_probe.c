/* ship_probe -- where does the REFERENCE renderer put the ship, in the same
 * 256x96 window the SMS encodes?
 *
 * Renders one frame twice: once with the ship suppressed (expl_ctr = 42, the
 * same trick dump_road2.c uses) and once normally. The pixels that differ ARE
 * the ship. That gives its exact rows/cols in full-screen coordinates with no
 * arithmetic to get wrong, which is then converted into the SMS row the
 * sprite must be drawn at.
 *
 * Usage: ship_probe <data_dir> [entry] [ship_y]
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../../skyroads-32x/src/core/assets.h"
#include "../../skyroads-32x/src/core/play.h"
#include "../../skyroads-32x/src/core/render.h"
#include "../../skyroads-32x/src/core/gfx.h"

#define WIN_X 32
#define WIN_Y 33
#define WIN_W 256
#define WIN_H 96
#define WIN_TILE_Y 2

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

static sr_assets a;
static sr_road road;
static sr_play p;
static sr_render r;
static sr_fb fb_ship, fb_bare;

int main(int argc, char **argv)
{
    g_dir = argc > 1 ? argv[1] : ".";
    int entry = argc > 2 ? atoi(argv[2]) : 1;
    char err[256];
    memset(&a, 0, sizeof a);
    a.io = (sr_io){ io_read_file, NULL };
    if (!sr_assets_load(&a, a.io, err, sizeof err)) { puts(err); return 1; }
    if (!sr_assets_load_road(&a, entry, &road)) { puts("road"); return 1; }
    if (!sr_render_init(&r, &a)) { puts("render"); return 1; }
    sr_render_set_world(&r, &a);

    static const uint16_t ys[] = { 0x2800, 0x2c00, 0x3000, 0x3400, 0x3c4b };
    printf("  ship_y   alt  fullscreen_rows  window_rows   SMS_rows"
           "   road_surface(full/SMS)\n");
    for (unsigned k = 0; k < sizeof ys / sizeof ys[0]; k++) {
        sr_play_init(&p, &road, NULL, 0);
        p.z = 3u * 0x10000u;                 /* spawn row, flat ground */
        p.y = ys[k];

        p.expl_ctr = 0;
        sr_render_frame(&r, &fb_ship, &a, &p, 0, 0);
        p.expl_ctr = 42;                     /* suppress ship + shadow */
        sr_render_frame(&r, &fb_bare, &a, &p, 0, 0);

        int top = 1 << 30, bot = -1, lef = 1 << 30, rig = -1;
        int rowcnt[200];
        memset(rowcnt, 0, sizeof rowcnt);
        for (int y = 0; y < 200; y++)
            for (int x = 0; x < 320; x++)
                if (fb_ship.px[y * 320 + x] != fb_bare.px[y * 320 + x]) {
                    rowcnt[y]++;
                    if (y < top) top = y;
                    if (y > bot) bot = y;
                    if (x < lef) lef = x;
                    if (x > rig) rig = x;
                }
        /* the hull is the first contiguous run of changed rows; the shadow is
         * a separate run further down (or merges when the ship is grounded) */
        int hull_bot = top;
        while (hull_bot + 1 < 200 && rowcnt[hull_bot + 1]) hull_bot++;
        printf("   [rows %d..%d, hull run ends %d, height %d]\n",
               top, bot, hull_bot, hull_bot - top + 1);

        /* Road surface directly under the ship, from the SHIPLESS render:
         * scan up from the bottom of the window for the last road pixel in
         * the ship's centre column. */
        int cx = (lef + rig) / 2;
        int surface = -1;
        for (int y = WIN_Y; y < WIN_Y + WIN_H; y++)
            if (fb_bare.px[y * 320 + cx] != 0)
                { surface = y; break; }

        printf("  0x%04x  %4d   %3d..%-3d        %3d..%-3d      %3d..%-3d"
               "    %3d / %3d\n",
               ys[k], ys[k] / 0x80, top, bot,
               top - WIN_Y, bot - WIN_Y,
               top - WIN_Y + WIN_TILE_Y * 8, bot - WIN_Y + WIN_TILE_Y * 8,
               surface, surface - WIN_Y + WIN_TILE_Y * 8);
    }
    printf("\nformula check: SMS_top should equal (0x9d - alt) - %d + %d\n",
           WIN_Y, WIN_TILE_Y * 8);
    for (unsigned k = 0; k < sizeof ys / sizeof ys[0]; k++) {
        int alt = ys[k] / 0x80;
        printf("  ship_y=0x%04x -> predicted SMS_top = %d\n",
               ys[k], (0x9d - alt) - WIN_Y + WIN_TILE_Y * 8);
    }
    return 0;
}
