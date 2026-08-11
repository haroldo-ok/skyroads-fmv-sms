/* dump_road — headless SkyRoads road-view frame dumper.
 *
 * The road viewport in SkyRoads is a pure function of the track position
 * pos = z / 0x2000 (see src/core/render.c: obj = exp[pos & 7],
 * baserow = pos >> 3). The ship is a separate overlay drawn on top.
 *
 * So we can render every distinct road frame of a level offline, without
 * any ship, and later index into them at runtime from the physics.
 *
 * Ship suppression: setting expl_ctr = 42 makes sprite = 42/3 = 14 >= 14,
 * i.e. sprite = -1 (no ship), and the shadow is inside if(!p->expl_ctr).
 *
 * Usage: dump_road <data_dir> <entry> <out.raw> [max_frames]
 * Output: raw 8bpp frames, 320x138 each (the viewport only), plus a
 *         sidecar .pal of 256*3 6-bit VGA entries and a .txt manifest.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../../skyroads-32x/src/core/assets.h"
#include "../../skyroads-32x/src/core/render.h"
#include "../../skyroads-32x/src/core/play.h"
#include "../../skyroads-32x/src/core/gfx.h"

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
    const char *outpath = argc > 3 ? argv[3] : "road.raw";
    int max_frames = argc > 4 ? atoi(argv[4]) : 0;

    static sr_assets a;
    static sr_road road;
    static sr_render r;
    static sr_play p;
    static sr_fb fb;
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
    /* worlds cycle every 3 roads, exactly as game.c does it */
    if (!sr_assets_load_world(&a, (entry - 1) / 3)) {
        fprintf(stderr, "world load failed\n");
        return 1;
    }
    if (!sr_render_init(&r, &a)) {
        fprintf(stderr, "render init failed\n");
        return 1;
    }
    sr_render_set_world(&r, &a);

    sr_play_init(&p, &road, NULL, 0);
    p.expl_ctr = 42;          /* suppress ship + shadow */

    /* pos advances 8 per road row; render a bit past the end so the
     * finish line scrolls fully into view. */
    int frames = road.rows * 8;
    if (max_frames && frames > max_frames) frames = max_frames;

    FILE *f = fopen(outpath, "wb");
    if (!f) { perror("fopen"); return 1; }

    for (int pos = 0; pos < frames; pos++) {
        p.z = (uint32_t)pos * 0x2000u;
        sr_render_frame(&r, &fb, &a, &p, 0, 0);
        /* viewport only: screen rows 32..32+138 */
        fwrite(fb.px, 1, 320 * 200, f);
    }
    fclose(f);

    char palpath[1300];
    snprintf(palpath, sizeof palpath, "%s.pal", outpath);
    FILE *pf = fopen(palpath, "wb");
    for (int i = 0; i < 256; i++) {
        fputc(a.game_pal[i].r, pf);
        fputc(a.game_pal[i].g, pf);
        fputc(a.game_pal[i].b, pf);
    }
    fclose(pf);

    /* Dump the CARS sprite strip: 77 records of 30x24, column-major
     * (draw_ship reads cell[j*24 + i], j = screen column 0..28).
     * 0..13 = explosion frames, 14 + 9*tilt + 3*pitch + flame = ship. */
    if (a.cars.n_picts > 0) {
        const sr_pict *cars = &a.cars.picts[0];
        size_t total = (size_t)cars->w * cars->h;
        int nsprites = (int)(total / 720);
        char carspath[1300];
        snprintf(carspath, sizeof carspath, "%s.cars", outpath);
        FILE *cf = fopen(carspath, "wb");
        fputc(nsprites & 0xff, cf); fputc(nsprites >> 8, cf);
        for (int s = 0; s < nsprites; s++) {
            const uint8_t *cell = cars->pixels + (size_t)s * 720;
            /* transpose to row-major 29 wide x 24 tall */
            for (int i = 0; i < 24; i++)
                for (int j = 0; j < 29; j++)
                    fputc(cell[j * 24 + i], cf);
        }
        fclose(cf);
        printf("cars: %d sprites (%dx%d strip)\n", nsprites, cars->w, cars->h);
    }

    /* Dump the road grid too — the SMS build needs it for physics. */
    char gridpath[1300];
    snprintf(gridpath, sizeof gridpath, "%s.grid", outpath);
    FILE *gf = fopen(gridpath, "wb");
    fputc(road.gravity & 0xff, gf); fputc(road.gravity >> 8, gf);
    fputc(road.word2 & 0xff, gf);   fputc(road.word2 >> 8, gf);
    fputc(road.word3 & 0xff, gf);   fputc(road.word3 >> 8, gf);
    fputc(road.rows & 0xff, gf);    fputc(road.rows >> 8, gf);
    for (int i = 0; i < road.rows * 7; i++) {
        fputc(road.cells[i] & 0xff, gf);
        fputc(road.cells[i] >> 8, gf);
    }
    fclose(gf);

    printf("entry=%d rows=%d frames=%d gravity=%d w2=%d w3=%d\n",
           entry, road.rows, frames, road.gravity, road.word2, road.word3);
    printf("wrote %s (%ld bytes), %s, %s\n", outpath,
           (long)frames * 320 * SR_VIEW_H, palpath, gridpath);
    return 0;
}
