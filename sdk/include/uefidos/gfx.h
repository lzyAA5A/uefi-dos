/*
 * UEFI-DOS -- drawing on a pixel framebuffer from a native program.
 *
 * The console was the only output a native program had.  svc->gfx_* (DOS API
 * 1.07) hands out an 8-bit framebuffer with the sixteen EGA/VGA colours, so a
 * program can draw windows, boxes, bars and its own text -- and the same
 * picture shows up in the harness frame dump, on a panel, or in a screendump.
 *
 * Header-only: every function is `static` and marked unused, so a program pays
 * only for what it calls.
 *
 *     if (gfx_begin(640, 350) == 0) {
 *         gfx_clear(1);
 *         gfx_fill(20, 20, 200, 100, 7);
 *         gfx_text(24, 24, "hello", 0);
 *         gfx_flip();
 *     }
 *     gfx_end();
 */
#ifndef UEFIDOS_SDK_GFX_H
#define UEFIDOS_SDK_GFX_H

#include "runtime.h"
#include "font8x8.h"

/* the sixteen colours, named, so a picture reads like a picture */
#define GFX_BLACK        0
#define GFX_BLUE         1
#define GFX_GREEN        2
#define GFX_CYAN         3
#define GFX_RED          4
#define GFX_MAGENTA      5
#define GFX_BROWN        6
#define GFX_LIGHTGREY    7
#define GFX_DARKGREY     8
#define GFX_LIGHTBLUE    9
#define GFX_LIGHTGREEN  10
#define GFX_LIGHTCYAN   11
#define GFX_LIGHTRED    12
#define GFX_LIGHTMAGENTA 13
#define GFX_YELLOW      14
#define GFX_WHITE       15

#define GFX_TRANSPARENT 0xFF

static int gfx_on;
static int gfx_fw, gfx_fh;
static unsigned char *gfx_px;

static __attribute__((unused)) int gfx_begin(int w, int h)
{
    if (!g_api || !g_api->svc || g_api->version < 0x0107u || !g_api->svc->gfx_begin)
        return -1;
    if (g_api->svc->gfx_begin((u16)w, (u16)h) != 0) return -2;
    gfx_px = (unsigned char *)g_api->svc->gfx_frame();
    if (!gfx_px) return -3;
    gfx_fw = w;
    gfx_fh = h;
    gfx_on = 1;
    return 0;
}

static __attribute__((unused)) int gfx_width(void) { return gfx_fw; }
static __attribute__((unused)) int gfx_height(void) { return gfx_fh; }
static __attribute__((unused)) int gfx_ready(void) { return gfx_on; }

static __attribute__((unused)) void gfx_flip(void)
{
    if (gfx_on) g_api->svc->gfx_flip();
}

static __attribute__((unused)) void gfx_end(void)
{
    if (gfx_on && g_api && g_api->svc && g_api->svc->gfx_end) g_api->svc->gfx_end();
    gfx_on = 0;
    gfx_px = 0;
}

static __attribute__((unused)) void gfx_px_set(int x, int y, unsigned char c)
{
    if (!gfx_on || x < 0 || y < 0 || x >= gfx_fw || y >= gfx_fh) return;
    gfx_px[y * gfx_fw + x] = c;
}

static __attribute__((unused)) unsigned char gfx_px_get(int x, int y)
{
    if (!gfx_on || x < 0 || y < 0 || x >= gfx_fw || y >= gfx_fh) return 0;
    return gfx_px[y * gfx_fw + x];
}

static __attribute__((unused)) void gfx_clear(unsigned char c)
{
    int i, n = gfx_fw * gfx_fh;
    for (i = 0; i < n; i++) gfx_px[i] = c;
}

static __attribute__((unused)) void gfx_fill(int x, int y, int w, int h, unsigned char c)
{
    int i, j;
    for (j = 0; j < h; j++)
        for (i = 0; i < w; i++) gfx_px_set(x + i, y + j, c);
}

static __attribute__((unused)) void gfx_hline(int x, int y, int w, unsigned char c)
{
    gfx_fill(x, y, w, 1, c);
}

static __attribute__((unused)) void gfx_vline(int x, int y, int h, unsigned char c)
{
    gfx_fill(x, y, 1, h, c);
}

/* a one pixel outline */
static __attribute__((unused)) void gfx_box(int x, int y, int w, int h, unsigned char c)
{
    gfx_hline(x, y, w, c);
    gfx_hline(x, y + h - 1, w, c);
    gfx_vline(x, y, h, c);
    gfx_vline(x + w - 1, y, h, c);
}

/* a raised panel: light above and left, dark below and right */
static __attribute__((unused)) void gfx_bevel(int x, int y, int w, int h,
                                              unsigned char light, unsigned char dark)
{
    gfx_hline(x, y, w, light);
    gfx_vline(x, y, h, light);
    gfx_hline(x, y + h - 1, w, dark);
    gfx_vline(x + w - 1, y, h, dark);
}

/* one 8x8 character; `bg` GFX_TRANSPARENT leaves what is under it alone */
static __attribute__((unused)) void gfx_char(int x, int y, int ch,
                                             unsigned char fg, unsigned char bg)
{
    const unsigned char *g;
    int row, col;
    if (ch < 0x20 || ch > 0x7E) ch = (ch == 0x09) ? ' ' : '.';
    g = uefidos_font8x8[ch - 0x20];
    for (row = 0; row < 8; row++) {
        unsigned char bits = g[row];
        for (col = 0; col < 8; col++) {
            if (bits & (0x01 << col))   /* font8x8_basic: bit 0 = leftmost */
                gfx_px_set(x + col, y + row, fg);
            else if (bg != GFX_TRANSPARENT)
                gfx_px_set(x + col, y + row, bg);
        }
    }
}

static __attribute__((unused)) void gfx_text(int x, int y, const char *s,
                                             unsigned char fg, unsigned char bg)
{
    int cx = x;
    if (!s) return;
    for (; *s; s++) {
        if (*s == '\n') { cx = x; y += 8; continue; }
        gfx_char(cx, y, (unsigned char)*s, fg, bg);
        cx += 8;
    }
}

/* the same, but never draws past `maxx` -- a title or a URL gets clipped */
static __attribute__((unused)) void gfx_text_clip(int x, int y, const char *s,
                                                  unsigned char fg, unsigned char bg,
                                                  int maxx)
{
    int cx = x;
    if (!s) return;
    for (; *s && cx + 8 <= maxx; s++) {
        gfx_char(cx, y, (unsigned char)*s, fg, bg);
        cx += 8;
    }
}

/* a shaded desktop background: the classic 2x2 dither in two blues */
static __attribute__((unused)) void gfx_desktop(unsigned char a, unsigned char b)
{
    int x, y;
    for (y = 0; y < gfx_fh; y++)
        for (x = 0; x < gfx_fw; x++)
            gfx_px[y * gfx_fw + x] = (unsigned char)(((x + y) & 1) ? a : b);
}

#endif
