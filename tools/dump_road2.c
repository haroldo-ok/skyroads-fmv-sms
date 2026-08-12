/* dump_road2 — road-only window dumper for the multi-level encoder.
 *
 * Differences from dump_road.c (v1, kept for reference/regression):
 *
 *  1. BACKGROUND SEPARATION. sr_render_frame() starts with
 *         memcpy(fb->px, r->pristine, ...)
 *     i.e. the static world backdrop, and paints road geometry over it.
 *     We render every frame TWICE, with pristine filled with two different
 *     constants. A pixel the road wrote is identical in both renders; a
 *     pixel left as backdrop differs. That is an exact classifier -- it
 *     stays correct even when the road legitimately paints the same colour
 *     as one of the fills. Background pixels are emitted as BG_MARK.
 *
 *  2. WINDOW ONLY. v1 wrote whole 320x200 frames (27 MB for level 1); we
 *     only ever encode a 256x96 window, so write just that (10.8 MB).
 *
 *  3. Emits 8bpp *road-palette indices*, NOT RGB-quantised colours. Those
 *     indices come from the fixed sr_quad[] fill table, so they mean the
 *     same thing in every level even though each level's 72-colour palette
 *     renders them differently. That is what lets all 30 levels share one
 *     tile dictionary, with only the 16-entry CRAM changing per level.
 *
 * Usage: dump_road2 <data_dir> <entry> <out.win> [max_frames]
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../../skyroads-32x/src/core/assets.h"
#include "../../skyroads-32x/src/core/render.h"
#include "../../skyroads-32x/src/core/play.h"
#include "../../skyroads-32x/src/core/gfx.h"

/* the window we actually encode, in full-screen coordinates */
#define WIN_X   32
#define WIN_Y   33          /* viewport starts at row 32, WIN_Y=1 inside it */
#define WIN_W   256
#define WIN_H   96
#define BG_MARK 0xFF        /* "static backdrop here" */

static const char *g_dir;

static void *io_read_file(const char *name, size_t *out_size)
{
    char path[1200], upper[64];
    size_t n = strlen(name);
    for (size_t i = 0; i <= n && i < sizeof upper; i++) {
        char c = name[i];
        upper[i] = (char)((c >= 'a' && c <= 'z') ? c - 32 : c);
    }
    for (int attempt = 0; attempt < 2; attempt++) {
        snprintf(path, sizeof path, "%s/%s", g_dir, attempt ? upper : name);
        FILE *f = fopen(path, "rb");
        if (!f) continue;
        fseek(f, 0, SEEK_END);
        long size = ftell(f);
        fseek(f, 0, SEEK_SET);
        void *buf = malloc((size_t)size);
        if (fread(buf, 1, (size_t)size, f) != (size_t)size) {
            fclose(f); free(buf); return NULL;
        }
        fclose(f);
        *out_size = (size_t)size;
        return buf;
    }
    return NULL;
}

int main(int argc, char **argv)
{
    g_dir = argc > 1 ? argv[1] : ".";
    int entry = argc > 2 ? atoi(argv[2]) : 1;
    const char *outpath = argc > 3 ? argv[3] : "road.win";
    int max_frames = argc > 4 ? atoi(argv[4]) : 0;

    static sr_assets a;
    static sr_road road;
    static sr_render r;
    static sr_play p;
    static sr_fb fb_a, fb_b;
    char err[256];

    memset(&a, 0, sizeof a);
    a.io = (sr_io){ io_read_file, NULL };
    if (!sr_assets_load(&a, a.io, err, sizeof err)) {
        fprintf(stderr, "assets load failed: %s\n", err);
        return 1;
    }
    if (!sr_assets_load_road(&a, entry, &road)) {
        fprintf(stderr, "road %d load failed\n", entry);
        return 1;
    }
    if (!sr_assets_load_world(&a, (entry - 1) / 3)) {
        fprintf(stderr, "world load failed\n");
        return 1;
    }
    if (!sr_render_init(&r, &a)) {
        fprintf(stderr, "render init failed\n");
        return 1;
    }
    sr_render_set_world(&r, &a);

    /* keep a copy of the real backdrop so we can report what we discarded */
    static uint8_t real_bg[SR_SCREEN_W * SR_SCREEN_H];
    memcpy(real_bg, r.pristine, sizeof real_bg);

    sr_play_init(&p, &road, NULL, 0);
    p.expl_ctr = 42;          /* suppress ship + shadow */

    int frames = road.rows * 8;
    if (max_frames && frames > max_frames) frames = max_frames;

    FILE *f = fopen(outpath, "wb");
    if (!f) { perror("fopen"); return 1; }

    static uint8_t line[WIN_W];
    long bgpix = 0, roadpix = 0;

    for (int pos = 0; pos < frames; pos++) {
        p.z = (uint32_t)pos * 0x2000u;

        memset(r.pristine, 0x00, SR_SCREEN_W * SR_SCREEN_H);
        sr_render_frame(&r, &fb_a, &a, &p, 0, 0);
        memset(r.pristine, 0xAA, SR_SCREEN_W * SR_SCREEN_H);
        sr_render_frame(&r, &fb_b, &a, &p, 0, 0);

        for (int y = 0; y < WIN_H; y++) {
            const uint8_t *ra = fb_a.px + (WIN_Y + y) * 320 + WIN_X;
            const uint8_t *rb = fb_b.px + (WIN_Y + y) * 320 + WIN_X;
            for (int x = 0; x < WIN_W; x++) {
                if (ra[x] == rb[x]) { line[x] = ra[x]; roadpix++; }
                else                { line[x] = BG_MARK; bgpix++; }
            }
            fwrite(line, 1, WIN_W, f);
        }
    }
    fclose(f);

    /* sidecars: palette, backdrop (windowed), grid */
    char path[1300];
    snprintf(path, sizeof path, "%s.pal", outpath);
    FILE *pf = fopen(path, "wb");
    for (int i = 0; i < 256; i++) {
        fputc(a.game_pal[i].r, pf);
        fputc(a.game_pal[i].g, pf);
        fputc(a.game_pal[i].b, pf);
    }
    fclose(pf);

    snprintf(path, sizeof path, "%s.bg", outpath);
    FILE *bf = fopen(path, "wb");
    for (int y = 0; y < WIN_H; y++)
        fwrite(real_bg + (WIN_Y + y) * 320 + WIN_X, 1, WIN_W, bf);
    fclose(bf);

    snprintf(path, sizeof path, "%s.grid", outpath);
    FILE *gf = fopen(path, "wb");
    fputc(road.gravity & 0xff, gf); fputc(road.gravity >> 8, gf);
    fputc(road.word2 & 0xff, gf);   fputc(road.word2 >> 8, gf);
    fputc(road.word3 & 0xff, gf);   fputc(road.word3 >> 8, gf);
    fputc(road.rows & 0xff, gf);    fputc(road.rows >> 8, gf);
    for (int i = 0; i < road.rows * 7; i++) {
        fputc(road.cells[i] & 0xff, gf);
        fputc(road.cells[i] >> 8, gf);
    }
    fclose(gf);

    /* the CARS strip is level-independent; dump it once (entry 1) */
    if (entry == 1 && a.cars.n_picts > 0) {
        const sr_pict *cars = &a.cars.picts[0];
        int nsprites = (int)(((size_t)cars->w * cars->h) / 720);
        snprintf(path, sizeof path, "%s.cars", outpath);
        FILE *cf = fopen(path, "wb");
        fputc(nsprites & 0xff, cf); fputc(nsprites >> 8, cf);
        for (int s = 0; s < nsprites; s++) {
            const uint8_t *cell = cars->pixels + (size_t)s * 720;
            for (int i = 0; i < 24; i++)
                for (int j = 0; j < 29; j++)
                    fputc(cell[j * 24 + i], cf);
        }
        fclose(cf);
    }

    printf("entry=%2d rows=%3d frames=%4d  road %.1f%% of window  "
           "grav=%d w2=%d w3=%d\n",
           entry, road.rows, frames,
           100.0 * roadpix / (roadpix + bgpix),
           road.gravity, road.word2, road.word3);
    return 0;
}
