/* Title screen + level select -- see menu.h.
 *
 * Screen flow:
 *   title    art + "PRESS START", any button ->
 *   select   grid of level numbers, D-pad moves, button 1 confirms,
 *            button 2 goes back to the title.
 *
 * The menus run their own little frame loop (wait for VBlank, read pad, redraw
 * the cursor) rather than sharing the game loop, because none of the video
 * streaming machinery is active here and the game loop is built around it.
 */
#include "SMSlib.h"
#include "menu.h"
#include "menu_data.h"
#include "../gen/video_data.h"

/* The grid is sized from the level count: four columns, as many rows as it
 * takes, centred horizontally. Cells past the last level are left blank and
 * cannot be selected. */
#define GRID_COLS   4
#define GRID_ROWS   ((NLEVELS + GRID_COLS - 1) / GRID_COLS)
#define GRID_X      ((32 - GRID_COLS * CELL_W) / 2)
#define GRID_Y      7
#define CELL_W      4          /* tiles per cell, horizontally */
#define CELL_H      3

/* Menu text is drawn with the font at FONT_TILE0; palette entry 1 is white in
 * the title palette, so plain tiles read correctly on both screens. */
static const char font_chars[] = FONT_CHARS;

static unsigned char glyph(char c)
{
    unsigned char i;
    if (c >= 'a' && c <= 'z') c = (char)(c - 32);
    for (i = 0; i < sizeof(font_chars) - 1; i++)
        if (font_chars[i] == c) return i;
    return 0;                                  /* unknown -> space */
}

static void put_char(unsigned char x, unsigned char y, char c)
{
    SMS_setNextTileatXY(x, y);
    SMS_setTile((unsigned int)(FONT_TILE0 + glyph(c)));
}

static void put_str(unsigned char x, unsigned char y, const char *s)
{
    while (*s) {
        put_char(x, y, *s);
        x++;
        s++;
    }
}

static void put_num(unsigned char x, unsigned char y, unsigned int v)
{
    put_char(x, y, (char)('0' + (v / 10) % 10));
    put_char(x + 1, y, (char)('0' + v % 10));
}

static void clear_screen(unsigned int tile)
{
    unsigned char x, y;
    for (y = 0; y < MENU_TH; y++) {
        SMS_setNextTileatXY(0, y);
        for (x = 0; x < MENU_TW; x++)
            SMS_setTile(tile);
    }
}

/* Wait for every button to be released, so one press is not consumed twice
 * by two consecutive screens. */
static void wait_release(void)
{
    while (SMS_getKeysStatus() &
           (PORT_A_KEY_1 | PORT_A_KEY_2 | PORT_A_KEY_UP | PORT_A_KEY_DOWN |
            PORT_A_KEY_LEFT | PORT_A_KEY_RIGHT))
        SMS_waitForVBlank();
}

static void load_menu_gfx(void)
{
    SMS_loadTiles(title_tiles, TITLE_TILE0, TITLE_NTILES * 32);
    SMS_loadTiles(font_tiles, FONT_TILE0, FONT_NTILES * 32);
    SMS_loadBGPalette(menu_palette);
}

static void draw_title(void)
{
    unsigned char x, y;
    const unsigned int *m = title_map;
    for (y = 0; y < MENU_TH; y++) {
        SMS_setNextTileatXY(0, y);
        for (x = 0; x < MENU_TW; x++)
            SMS_setTile(*m++);
    }
}

static void title_screen(void)
{
    unsigned char blink = 0;

    disp_off = 1;
    SMS_displayOff();
    load_menu_gfx();
    draw_title();
    SMS_initSprites();
    SMS_finalizeSprites();
    SMS_copySpritestoSAT();
    SMS_displayOn();
    disp_off = 0;

    wait_release();

    for (;;) {
        SMS_waitForVBlank();
        blink++;
        /* "PRESS BUTTON" pulses so the screen never looks frozen */
        if ((blink & 31) == 0)
            put_str(10, 22, (blink & 32) ? "PRESS BUTTON" : "            ");
        if (SMS_getKeysStatus() & (PORT_A_KEY_1 | PORT_A_KEY_2))
            break;
    }
    wait_release();
}

static void draw_cell(unsigned char col, unsigned char row, unsigned char sel)
{
    unsigned char x = (unsigned char)(GRID_X + col * CELL_W);
    unsigned char y = (unsigned char)(GRID_Y + row * CELL_H);
    unsigned int n = (unsigned int)(row * GRID_COLS + col + 1);

    if (n > NLEVELS) {
        put_str(x, y, "   ");
        return;
    }
    SMS_setNextTileatXY(x, y);
    SMS_setTile(sel ? (unsigned int)(FONT_TILE0 + FONT_CURSOR) : 0);
    put_num((unsigned char)(x + 1), y, n);
}

static unsigned int select_screen(void)
{
    unsigned char col = 0, row = 0;
    unsigned char c, r;
    unsigned int keys, prev = 0xffff;

    disp_off = 1;
    SMS_displayOff();
    clear_screen(0);                           /* tile 0 is the blank tile */
    put_str(10, 3, "SELECT LEVEL");
    put_str(6, 22, "1-START  2-BACK");
    for (r = 0; r < GRID_ROWS; r++)
        for (c = 0; c < GRID_COLS; c++)
            draw_cell(c, r, (unsigned char)(c == col && r == row));
    SMS_displayOn();
    disp_off = 0;
    wait_release();

    for (;;) {
        SMS_waitForVBlank();
        keys = SMS_getKeysStatus();
        if (keys != prev) {                    /* edge-triggered movement */
            unsigned char oc = col, orow = row;
            if (keys & PORT_A_KEY_LEFT)  col = (unsigned char)(col ? col - 1 : GRID_COLS - 1);
            if (keys & PORT_A_KEY_RIGHT) col = (unsigned char)((col + 1) % GRID_COLS);
            if (keys & PORT_A_KEY_UP)    row = (unsigned char)(row ? row - 1 : GRID_ROWS - 1);
            if (keys & PORT_A_KEY_DOWN)  row = (unsigned char)((row + 1) % GRID_ROWS);
            if (col != oc || row != orow) {
                draw_cell(oc, orow, 0);
                draw_cell(col, row, 1);
            }
            if ((keys & PORT_A_KEY_1) &&
                (unsigned int)(row * GRID_COLS + col) < NLEVELS) {
                wait_release();
                return (unsigned int)(row * GRID_COLS + col);
            }
            if (keys & PORT_A_KEY_2)
                return 0xffff;                 /* back to the title */
            prev = keys;
        }
    }
}

unsigned int menu_run(void)
{
    for (;;) {
        unsigned int lv;
        title_screen();
        lv = select_screen();
        if (lv != 0xffff)
            return lv;
    }
}
