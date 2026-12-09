/*
 * gfx.c - Zeichnen in den Backbuffer, Schrift, Icons, Blit ins VRAM
 */
#include <exec/types.h>
#include <intuition/intuition.h>
#include <devices/timer.h>
#include <libraries/Picasso96.h>
#include <proto/exec.h>
#include <proto/timer.h>
#include <proto/Picasso96.h>
#include <cybergraphx/cybergraphics.h>
#include <proto/cybergraphics.h>
#include <string.h>
#include "apx.h"

typedef struct { UBYTE w, h; BYTE xo, yo; UBYTE adv; UWORD off; } Glyph;
#include "font_ui.h"
#include "font_bold.h"
#include "font_small.h"

extern struct Library *P96Base;
extern struct Library *CyberGfxBase;    /* nur ohne Picasso96 (MorphOS, CyberGraphX) */
extern struct Device *TimerBase;

LONG SW, SH;
ULONG *bb;
struct Screen *scr;
struct Window *win;
BOOL gfx_inwin;
LONG gfx_ox, gfx_oy;

/* Mauskoordinaten eines Fensters -> Innenbereich, wie auf dem eigenen Bildschirm
 * nie ausserhalb */
LONG im_x(LONG x)
{
    x -= gfx_ox;
    return x < 0 ? 0 : x >= SW ? SW - 1 : x;
}

LONG im_y(LONG y)
{
    y -= gfx_oy;
    return y < 0 ? 0 : y >= SH ? SH - 1 : y;
}

static LONG clx0, cly0, clx1, cly1;

ULONG now_us(void)
{
    struct timeval tv;
    GetSysTime(&tv);
    return tv.tv_secs * 1000000UL + tv.tv_micro;
}

void gfx_clip(LONG x0, LONG y0, LONG x1, LONG y1)
{
    clx0 = x0 < 0 ? 0 : x0;
    cly0 = y0 < 0 ? 0 : y0;
    clx1 = x1 > SW ? SW : x1;
    cly1 = y1 > SH ? SH : y1;
}

void gfx_noclip(void)
{
    gfx_clip(0, 0, SW, SH);
}

void fill(LONG x, LONG y, LONG w, LONG h, ULONG c)
{
    LONG x1 = x + w, y1 = y + h, i, j;
    if (x < clx0) x = clx0;
    if (y < cly0) y = cly0;
    if (x1 > clx1) x1 = clx1;
    if (y1 > cly1) y1 = cly1;
    for (j = y; j < y1; j++) {
        ULONG *p = bb + j * SW;
        for (i = x; i < x1; i++)
            p[i] = c;
    }
}

void frame(LONG x, LONG y, LONG w, LONG h, ULONG c)
{
    fill(x, y, w, 1, c);
    fill(x, y + h - 1, w, 1, c);
    fill(x, y, 1, h, c);
    fill(x + w - 1, y, 1, h, c);
}

void pset(LONG x, LONG y, ULONG c)
{
    if (x >= clx0 && x < clx1 && y >= cly0 && y < cly1)
        bb[y * SW + x] = c;
}

void line(LONG x0, LONG y0, LONG x1, LONG y1, ULONG c)
{
    LONG dx = x1 > x0 ? x1 - x0 : x0 - x1, sx = x0 < x1 ? 1 : -1;
    LONG dy = y1 > y0 ? y0 - y1 : y1 - y0, sy = y0 < y1 ? 1 : -1;
    LONG err = dx + dy, e2;
    for (;;) {
        pset(x0, y0, c);
        if (x0 == x1 && y0 == y1)
            break;
        e2 = 2 * err;
        if (e2 >= dy) { err += dy; x0 += sx; }
        if (e2 <= dx) { err += dx; y0 += sy; }
    }
}

/* Linie im Ameisenmuster (schwarz/weiss, diagonal laufend) */
void ant_line(LONG x0, LONG y0, LONG x1, LONG y1, LONG phase)
{
    LONG dx = x1 > x0 ? x1 - x0 : x0 - x1, sx = x0 < x1 ? 1 : -1;
    LONG dy = y1 > y0 ? y0 - y1 : y1 - y0, sy = y0 < y1 ? 1 : -1;
    LONG err = dx + dy, e2;
    for (;;) {
        pset(x0, y0, (((x0 + y0 + phase) >> 2) & 1) ? 0xFF000000 : 0xFFFFFFFF);
        if (x0 == x1 && y0 == y1)
            break;
        e2 = 2 * err;
        if (e2 >= dy) { err += dy; x0 += sx; }
        if (e2 <= dx) { err += dx; y0 += sy; }
    }
}

void circle(LONG cx, LONG cy, LONG r, ULONG c)
{
    LONG x = r, y = 0, err = 1 - r;
    if (r <= 0) {
        pset(cx, cy, c);
        return;
    }
    while (x >= y) {
        pset(cx + x, cy + y, c); pset(cx - x, cy + y, c);
        pset(cx + x, cy - y, c); pset(cx - x, cy - y, c);
        pset(cx + y, cy + x, c); pset(cx - y, cy + x, c);
        pset(cx + y, cy - x, c); pset(cx - y, cy - x, c);
        y++;
        if (err < 0)
            err += 2 * y + 1;
        else {
            x--;
            err += 2 * (y - x) + 1;
        }
    }
}

/* ---- Schrift ---- */

/* UTF-8 -> Latin-1 (nur 2-Byte-Folgen, reicht fuer Umlaute) */
static ULONG next_char(const UBYTE **sp)
{
    const UBYTE *s = *sp;
    ULONG c = *s++;
    if ((c & 0xE0) == 0xC0 && (*s & 0xC0) == 0x80) {
        c = ((c & 0x1F) << 6) | (*s++ & 0x3F);
        if (c > 255)
            c = '?';
    } else if (c >= 0x80) {
        /* laengere Folge: ueberspringen, Gedankenstrich als '-' */
        ULONG u = (c & 0xF0) == 0xE0 ? (c & 0x0F) : (c & 0x07);
        LONG n = (c & 0xF0) == 0xE0 ? 2 : (c & 0xF8) == 0xF0 ? 3 : 0, i;
        for (i = 0; i < n && (*s & 0xC0) == 0x80; i++)
            u = (u << 6) | (*s++ & 0x3F);
        c = (u == 0x2013 || u == 0x2014 || u == 0x2212) ? '-' : '?';
    }
    *sp = s;
    return c;
}

static LONG draw_text(LONG x, LONG y, const char *str, ULONG col,
                      const Glyph *gl, const UBYTE *alpha)
{
    const UBYTE *s = (const UBYTE *)str;
    ULONG crb = col & 0xFF00FF, cg = col & 0x00FF00;
    while (*s) {
        ULONG c = next_char(&s);
        const Glyph *g = &gl[c];
        LONG gx = x + g->xo, gy = y + g->yo, i, j;
        const UBYTE *a = alpha + g->off;
        for (j = 0; j < g->h; j++) {
            LONG py = gy + j;
            if (py < cly0 || py >= cly1)
                continue;
            for (i = 0; i < g->w; i++) {
                LONG px = gx + i;
                ULONG av = a[j * g->w + i], d, rb, gg;
                if (!av || px < clx0 || px >= clx1)
                    continue;
                av += av >> 7;
                d = bb[py * SW + px];
                rb = ((crb * av + (d & 0xFF00FF) * (256 - av)) >> 8) & 0xFF00FF;
                gg = ((cg * av + (d & 0x00FF00) * (256 - av)) >> 8) & 0x00FF00;
                bb[py * SW + px] = 0xFF000000 | rb | gg;
            }
        }
        x += g->adv;
    }
    return x;
}

LONG text(LONG x, LONG y, const char *s, ULONG c)
{
    return draw_text(x, y, s, c, fui_glyphs, fui_alpha);
}

LONG text_bold(LONG x, LONG y, const char *s, ULONG c)
{
    return draw_text(x, y, s, c, fbold_glyphs, fbold_alpha);
}

LONG text_small(LONG x, LONG y, const char *s, ULONG c)
{
    return draw_text(x, y, s, c, fsm_glyphs, fsm_alpha);
}

LONG text_small_width(const char *str)
{
    const UBYTE *s = (const UBYTE *)str;
    LONG w = 0;
    while (*s)
        w += fsm_glyphs[next_char(&s)].adv;
    return w;
}

LONG text_width(const char *str)
{
    const UBYTE *s = (const UBYTE *)str;
    LONG w = 0;
    while (*s)
        w += fui_glyphs[next_char(&s)].adv;
    return w;
}

/* ---- Werkzeug-Icons (aus PhotoCraft, siehe assets/icons/ATTRIBUTION.md):
 * Alpha-Masken mit weichen Kanten, in Farbe c ueber den Hintergrund gemischt ---- */
#include "icon_data.h"

static void icon_draw(LONG x, LONG y, const UBYTE *a, LONG n, ULONG c)
{
    LONG i, j;
    ULONG crb = c & 0xFF00FF, cg = c & 0x00FF00;
    for (j = 0; j < n; j++) {
        if (y + j < cly0 || y + j >= cly1)
            continue;
        for (i = 0; i < n; i++) {
            ULONG k = a[j * n + i], *p, d;
            if (!k || x + i < clx0 || x + i >= clx1)
                continue;
            p = bb + (y + j) * SW + x + i;
            d = *p;
            k += k >> 7;            /* 0..256 */
            *p = 0xFF000000
               | ((((d & 0xFF00FF) * (256 - k) + crb * k) >> 8) & 0xFF00FF)
               | ((((d & 0x00FF00) * (256 - k) + cg * k) >> 8) & 0x00FF00);
        }
    }
}

/* 16 x 16 (Optionsleiste, Protokoll, Textebene) */
void icon(LONG x, LONG y, LONG id, ULONG c)
{
    if (id >= 0 && id < T_COUNT)
        icon_draw(x, y, icon16[id], 16, c);
}

/* Oberflaechen-Icon (Groesse je Icon, siehe assets/icons/ui_map.txt) */
void uicon(LONG x, LONG y, LONG id, ULONG c)
{
    if (id >= 0 && id < UI_COUNT)
        icon_draw(x, y, ui_alpha + ui_off[id], ui_size[id], c);
}

LONG uicon_size(LONG id)
{
    return id >= 0 && id < UI_COUNT ? ui_size[id] : 0;
}

/* 20 x 20 (Werkzeugleiste) */
void icon_big(LONG x, LONG y, LONG id, ULONG c)
{
    if (id >= 0 && id < T_COUNT)
        icon_draw(x, y, icon20[id], 20, c);
}

/* ---- Blit Backbuffer -> VRAM ----
 * Ohne Picasso96API.library (MorphOS, reines CyberGraphX) dasselbe ueber
 * cybergraphics.library; gewaehlt wird einmal beim Start.
 * Bewusst nur ueber p96WritePixelArray: P96 sperrt selbst. Direktes
 * p96LockBitMap aus unserem Task hat sich zusammen mit anderen Tasks, die
 * den Bildschirm lesen (Screengrabber), auf Emu68 aufgehaengt - und war im
 * Benchmark nicht schneller (167 vs. 178 fps Vollbild). */
void blit(LONG x, LONG y, LONG w, LONG h)
{
    struct RenderInfo ri;

    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    if (x + w > SW) w = SW - x;
    if (y + h > SH) h = SH - y;
    if (w <= 0 || h <= 0)
        return;
    if (!P96Base) {
        WritePixelArray(bb, x, y, SW * 4, win->RPort, x + gfx_ox, y + gfx_oy, w, h, RECTFMT_ARGB);
        return;
    }
    ri.Memory = bb;
    ri.BytesPerRow = SW * 4;
    ri.pad = 0;
    ri.RGBFormat = RGBFB_A8R8G8B8;
    p96WritePixelArray(&ri, x, y, win->RPort, x + gfx_ox, y + gfx_oy, w, h);
}
