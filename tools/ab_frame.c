/* ab_frame -- dump the REFERENCE renderer's full frame (road + ship) as a PPM
 * in the same 256x96 window the SMS encodes, so it can be laid next to an
 * emulator screenshot pixel-for-pixel.
 *
 * This is the ground truth for "does the ship sit on the road": whatever this
 * produces is what the DOS game looks like.
 *
 * Usage: ab_frame <data_dir> <entry> <pos> <ship_y> <out.ppm>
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
static sr_fb fb;

int main(int argc, char **argv)
{
    g_dir = argc > 1 ? argv[1] : ".";
    int entry = argc > 2 ? atoi(argv[2]) : 1;
    unsigned pos = argc > 3 ? (unsigned)atoi(argv[3]) : 24;
    unsigned shipy = argc > 4 ? (unsigned)strtoul(argv[4], NULL, 0) : 0x2800;
    const char *out = argc > 5 ? argv[5] : "ref.ppm";
    char err[256];
    memset(&a, 0, sizeof a);
    a.io = (sr_io){ io_read_file, NULL };
    if (!sr_assets_load(&a, a.io, err, sizeof err)) { puts(err); return 1; }
    if (!sr_assets_load_road(&a, entry, &road)) { puts("road"); return 1; }
    /* WITHOUT this the pristine buffer stays zeroed and the "reference"
     * comes out with a black sky -- which is exactly the missing-backdrop
     * bug we are trying to measure. Load the world backdrop. */
    if (!sr_assets_load_world(&a, (entry - 1) / 3)) { puts("world"); return 1; }
    if (!sr_render_init(&r, &a)) { puts("render"); return 1; }
    sr_render_set_world(&r, &a);

    sr_play_init(&p, &road, NULL, 0);
    p.z = (uint32_t)pos * 0x2000u;
    p.y = (uint16_t)shipy;
    p.expl_ctr = 0;
    sr_render_frame(&r, &fb, &a, &p, 0, 0);

    /* the game's 256-colour VGA palette, 6 bits per channel */
    FILE *f = fopen(out, "wb");
    fprintf(f, "P6\n%d %d\n255\n", WIN_W, WIN_H);
    for (int y = 0; y < WIN_H; y++)
        for (int x = 0; x < WIN_W; x++) {
            uint8_t v = fb.px[(WIN_Y + y) * 320 + WIN_X + x];
            uint8_t rgb[3] = { (uint8_t)(a.game_pal[v].r * 255 / 63),
                               (uint8_t)(a.game_pal[v].g * 255 / 63),
                               (uint8_t)(a.game_pal[v].b * 255 / 63) };
            fwrite(rgb, 1, 3, f);
        }
    fclose(f);
    printf("wrote %s (entry %d, pos %u, ship_y 0x%04x)\n", out, entry, pos, shipy);
    return 0;
}
