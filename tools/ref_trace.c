/* Reference trajectory: run the ORIGINAL SkyRoads physics core with a fixed
 * input and print the state each tick, so the SMS port can be diffed
 * against it tick-for-tick. */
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
        void *b = malloc(s);
        fread(b, 1, s, f); fclose(f);
        *out_size = (size_t)s; return b;
    }
    return NULL;
}

int main(int argc, char **argv)
{
    g_dir = argc > 1 ? argv[1] : ".";
    int ticks = argc > 2 ? atoi(argv[2]) : 200;
    static sr_assets a; static sr_road road; static sr_play p;
    char err[256];
    memset(&a, 0, sizeof a);
    a.io = (sr_io){ io_read_file, NULL };
    if (!sr_assets_load(&a, a.io, err, sizeof err)) { puts(err); return 1; }
    if (!sr_assets_load_road(&a, 1, &road)) return 1;
    sr_play_init(&p, &road, NULL, 0);
    p.autopilot_on = 0;                 /* the SMS port has no autopilot yet */
    printf("tick speed    z        pos  x      y     res\n");
    for (int t = 0; t < ticks; t++) {
        p.accel = 1; p.steer = 0; p.jumpkey = 0;
        int r = sr_play_tick(&p);
        if (t % 10 == 0 || r != SR_RES_RUNNING)
            printf("%4d %5d %8lu %4lu %6u %5u %d\n", t, (int)p.speed,
                   (unsigned long)p.z, (unsigned long)(p.z / 0x2000),
                   p.x, p.y, r);
        if (r != SR_RES_RUNNING) break;
    }
    return 0;
}
