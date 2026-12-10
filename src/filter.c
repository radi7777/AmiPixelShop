/*
 * filter.c - Korrekturen (Bild-Menue) und Filter
 *
 * Gemeinsamer Ablauf fuer alle:
 *   begin   Kacheln im betroffenen Bereich sichern (Auswahl-Box oder Ebene)
 *   apply   Bereich + Rand aus den Originalen in einen Puffer holen
 *           (Nachbarschaftsfilter vormultipliziert), Filter rechnen,
 *           mit der Auswahl als weicher Maske zurueckschreiben
 *   commit  Originale ins Undo   /   cancel  Originale zurueckspielen
 * Die Vorschau im Dialog ruft apply bei jeder Reglerbewegung erneut auf.
 */
#include <exec/types.h>
#include <exec/memory.h>
#include <intuition/intuition.h>
#include <proto/exec.h>
#include <proto/intuition.h>
#include <string.h>
#include <stdio.h>
#include <math.h>
#include "apx.h"
#include "quant.h"

typedef struct Filter {
    LONG cmd;
    const char *name;           /* Dialogtitel und Undo-Name */
    LONG n;                     /* Anzahl Regler (0 = ohne Dialog) */
    DlgSlider sl[ADJ_NV];       /* 0..5 = AdjInfo.v, ab 6 = AdjInfo.x */
    LONG val[ADJ_NV];
    BOOL premul;                /* Nachbarschaftsfilter: vormultipliziert rechnen */
    LONG (*margin)(const LONG *v);
    void (*run)(ULONG *buf, LONG w, LONG h, const LONG *v, LONG ox, LONG oy);
    BOOL (*custom)(void (*preview)(void));     /* eigener Dialog statt Reglern */
} Filter;

/* ---- Sicherung / Anwenden ---- */

static Layer *fl_layer;
static Tile **fl_tiles;         /* Ebenen- oder Maskenkacheln */
static Tile **fl_orig;
static UBYTE *fl_has;
static LONG fl_x0, fl_y0, fl_x1, fl_y1;

static Tile *src_tile(LONG idx)
{
    return fl_has[idx] ? fl_orig[idx] : fl_tiles[idx];
}

static BOOL fl_begin(void)
{
    LONG n = doc->tw * doc->th, tx, ty;
    fl_layer = doc->layers[doc->active];
    doc_cache_below(doc->active);
    if (!doc_target_is_mask())
        doc_rasterize_text(fl_layer);
    fl_tiles = doc_target();
    if (doc->hassel) {
        fl_x0 = doc->selx0; fl_y0 = doc->sely0;
        fl_x1 = doc->selx1; fl_y1 = doc->sely1;
    } else {
        fl_x0 = fl_y0 = 0;
        fl_x1 = doc->w; fl_y1 = doc->h;
    }
    fl_orig = AllocVec(n * sizeof(Tile *), MEMF_ANY | MEMF_CLEAR);
    fl_has = AllocVec(n, MEMF_ANY | MEMF_CLEAR);
    if (!fl_orig || !fl_has)
        goto fail;
    for (ty = fl_y0 >> TILE_SHIFT; ty <= (fl_y1 - 1) >> TILE_SHIFT; ty++)
        for (tx = fl_x0 >> TILE_SHIFT; tx <= (fl_x1 - 1) >> TILE_SHIFT; tx++) {
            LONG idx = ty * doc->tw + tx;
            Tile *t = fl_tiles[idx];
            if (t && !(fl_orig[idx] = tile_clone(t)))
                goto fail;
            fl_has[idx] = 1;
        }
    return TRUE;
fail:
    if (fl_orig) {
        LONG i;
        for (i = 0; i < n; i++)
            if (fl_orig[i])
                FreeVec(fl_orig[i]);
        FreeVec(fl_orig);
    }
    if (fl_has)
        FreeVec(fl_has);
    fl_orig = NULL;
    fl_has = NULL;
    return FALSE;
}

static void fl_free(void)
{
    if (fl_orig) FreeVec(fl_orig);
    if (fl_has) FreeVec(fl_has);
    fl_orig = NULL;
    fl_has = NULL;
}

static void fl_commit(const char *name)
{
    LONG i, n = doc->tw * doc->th;
    doc_cache_drop();
    UndoRec *u = undo_begin_target(name);
    for (i = 0; i < n; i++)
        if (fl_has[i])
            undo_add(u, i, fl_orig[i]);     /* gehoert jetzt dem Undo */
    undo_commit(u);
    fl_free();
}

static void fl_cancel(void)
{
    LONG i, n = doc->tw * doc->th;
    doc_cache_drop();
    for (i = 0; i < n; i++)
        if (fl_has[i]) {
            if (fl_tiles[i])
                FreeVec(fl_tiles[i]);
            fl_tiles[i] = fl_orig[i];
            doc_mark_dirty(i % doc->tw, i / doc->tw);
        }
    fl_free();
}

/* Zeile aus den Originalen lesen, ausserhalb des Dokuments = 0 */
static void read_row(LONG sx, LONG sy, LONG n, ULONG *dst)
{
    while (n > 0) {
        Tile *t = src_tile((sy >> TILE_SHIFT) * doc->tw + (sx >> TILE_SHIFT));
        LONG off = sx & TILE_MASK, k = TILE_SIZE - off;
        if (k > n)
            k = n;
        if (t)
            memcpy(dst, t->px + ((sy & TILE_MASK) << TILE_SHIFT) + off, k * 4);
        else
            memset(dst, 0, k * 4);
        dst += k;
        sx += k;
        n -= k;
    }
}

static void to_premul(ULONG *p, LONG n)
{
    LONG i;
    for (i = 0; i < n; i++) {
        ULONG v = p[i], a = v >> 24, a2;
        if (a == 255)
            continue;
        a2 = a + (a >> 7);
        p[i] = (a << 24) | ((((v & 0xFF00FF) * a2) >> 8) & 0xFF00FF)
                         | ((((v & 0x00FF00) * a2) >> 8) & 0x00FF00);
    }
}

static void from_premul(ULONG *p, LONG n)
{
    LONG i;
    for (i = 0; i < n; i++) {
        ULONG v = p[i], a = v >> 24, inv, r, g, b;
        if (a == 255)
            continue;
        if (!a) {
            p[i] = 0;
            continue;
        }
        inv = (255 * 65536 + a / 2) / a;
        r = (((v >> 16) & 0xFF) * inv) >> 16;
        g = (((v >> 8) & 0xFF) * inv) >> 16;
        b = ((v & 0xFF) * inv) >> 16;
        if (r > 255) r = 255;
        if (g > 255) g = 255;
        if (b > 255) b = 255;
        p[i] = (a << 24) | (r << 16) | (g << 8) | b;
    }
}

/* o + (r - o) * s / 255, je Kanal */
static ULONG lerp_px(ULONG o, ULONG r, ULONG s)
{
    ULONG out = 0;
    LONG sh;
    for (sh = 0; sh < 32; sh += 8) {
        LONG a = (o >> sh) & 0xFF, b = (r >> sh) & 0xFF;
        out |= (ULONG)(a + ((b - a) * (LONG)s + 127) / 255) << sh;
    }
    return out;
}

static BOOL fl_apply(Filter *f)
{
    LONG m = f->margin ? f->margin(f->val) : 0;
    LONG rx0 = fl_x0 - m, ry0 = fl_y0 - m, rx1 = fl_x1 + m, ry1 = fl_y1 + m;
    LONG rw, rh, y, tx, ty;
    ULONG *buf;

    if (rx0 < 0) rx0 = 0;
    if (ry0 < 0) ry0 = 0;
    if (rx1 > doc->w) rx1 = doc->w;
    if (ry1 > doc->h) ry1 = doc->h;
    rw = rx1 - rx0;
    rh = ry1 - ry0;
    if (!(buf = AllocVec(rw * rh * 4, MEMF_ANY)))
        return FALSE;
    for (y = 0; y < rh; y++)
        read_row(rx0, ry0 + y, rw, buf + y * rw);
    if (f->premul)
        to_premul(buf, rw * rh);
    f->run(buf, rw, rh, f->val, rx0, ry0);
    if (f->premul)
        from_premul(buf, rw * rh);

    /* zurueckschreiben, nur innerhalb der Box, Auswahl als Maske */
    for (ty = fl_y0 >> TILE_SHIFT; ty <= (fl_y1 - 1) >> TILE_SHIFT; ty++)
        for (tx = fl_x0 >> TILE_SHIFT; tx <= (fl_x1 - 1) >> TILE_SHIFT; tx++) {
            LONG idx = ty * doc->tw + tx, x, yy;
            LONG ox0 = tx << TILE_SHIFT, oy0 = ty << TILE_SHIFT;
            LONG ax0 = fl_x0 > ox0 ? fl_x0 : ox0, ay0 = fl_y0 > oy0 ? fl_y0 : oy0;
            LONG ax1 = fl_x1 < ox0 + TILE_SIZE ? fl_x1 : ox0 + TILE_SIZE;
            LONG ay1 = fl_y1 < oy0 + TILE_SIZE ? fl_y1 : oy0 + TILE_SIZE;
            Tile *o = fl_orig[idx], *t = fl_tiles[idx];
            if (!doc->hassel) {
                /* ohne Auswahl: zeilenweise kopieren */
                if (!t) {
                    ULONG any = 0;
                    for (yy = ay0; yy < ay1 && !any; yy++) {
                        const ULONG *r = buf + (yy - ry0) * rw - rx0;
                        for (x = ax0; x < ax1; x++)
                            any |= r[x];
                    }
                    if (!any || !(t = tile_new())) {
                        doc_mark_dirty(tx, ty);
                        continue;
                    }
                    fl_tiles[idx] = t;
                }
                for (yy = ay0; yy < ay1; yy++)
                    CopyMem((APTR)(buf + (yy - ry0) * rw + (ax0 - rx0)),
                            t->px + ((yy & TILE_MASK) << TILE_SHIFT) + (ax0 & TILE_MASK), (ax1 - ax0) * 4);
                tile_update_flag(doc, t, tx, ty);
                if (t->flag == TF_EMPTY) {
                    FreeVec(t);
                    fl_tiles[idx] = NULL;
                }
                doc_mark_dirty(tx, ty);
                continue;
            }
            for (yy = ay0; yy < ay1; yy++) {
                const ULONG *r = buf + (yy - ry0) * rw - rx0;
                const UBYTE *sel = doc->hassel ? doc->sel + yy * doc->w : NULL;
                for (x = ax0; x < ax1; x++) {
                    LONG ti = ((yy & TILE_MASK) << TILE_SHIFT) | (x & TILE_MASK);
                    ULONG op = o ? o->px[ti] : 0, v = r[x];
                    if (sel)
                        v = sel[x] == 255 ? v : sel[x] ? lerp_px(op, v, sel[x]) : op;
                    if (!t) {
                        if (!v)
                            continue;
                        if (!(t = o ? tile_clone(o) : tile_new()))
                            continue;
                        fl_tiles[idx] = t;
                    }
                    t->px[ti] = v;
                }
            }
            if (t) {
                tile_update_flag(doc, t, tx, ty);
                if (t->flag == TF_EMPTY) {
                    FreeVec(t);
                    fl_tiles[idx] = NULL;
                }
            }
            doc_mark_dirty(tx, ty);
        }
    FreeVec(buf);
    return TRUE;
}

/* ---- Punktoperationen (Tabellen) ---- */

static UBYTE lut_r[256], lut_g[256], lut_b[256];

static void run_lut(ULONG *p, LONG w, LONG h, const LONG *v, LONG ox, LONG oy)
{
    LONG i, n = w * h;
    for (i = 0; i < n; i++) {
        ULONG c = p[i];
        p[i] = (c & 0xFF000000) | ((ULONG)lut_r[(c >> 16) & 0xFF] << 16)
             | ((ULONG)lut_g[(c >> 8) & 0xFF] << 8) | lut_b[c & 0xFF];
    }
}

static UBYTE clamp255(LONG v)
{
    return v < 0 ? 0 : v > 255 ? 255 : (UBYTE)v;
}

static void lut_all(void)
{
    memcpy(lut_g, lut_r, 256);
    memcpy(lut_b, lut_r, 256);
}

static void run_bricon(ULONG *p, LONG w, LONG h, const LONG *v, LONG ox, LONG oy)
{
    LONG i;
    float c = v[1] >= 0 ? 1.0f + v[1] / 50.0f : 1.0f + v[1] / 100.0f;
    for (i = 0; i < 256; i++)
        lut_r[i] = clamp255((LONG)((i - 127.5f) * c + 127.5f + v[0] * 0.66f + 0.5f));
    lut_all();
    run_lut(p, w, h, v, ox, oy);
}

LONG levels_ch[3][5];
static const LONG (*lv_cur)[5] = levels_ch;    /* Kanalwerte fuer run_levels */

/* Tonwerttabelle aus Input Black, Gamma*100, Input White, Output Black, Output White */
static void level_table(const LONG *v, UBYTE *out)
{
    LONG i, ib = v[0], iw = v[2] > v[0] ? v[2] : v[0] + 1;
    float g = v[1] / 100.0f;
    for (i = 0; i < 256; i++) {
        float t = (float)(i - ib) / (float)(iw - ib);
        if (t < 0.0f) t = 0.0f;
        if (t > 1.0f) t = 1.0f;
        t = powf(t, 1.0f / g);
        out[i] = clamp255((LONG)(v[3] + t * (v[4] - v[3]) + 0.5f));
    }
}

static BOOL level_neutral(const LONG *v)
{
    return v[1] == 0 || (v[0] == 0 && v[1] == 100 && v[2] == 255 && v[3] == 0 && v[4] == 255);
}

/* erst der Kanal, dann der Gesamtwert (RGB) */
static void run_levels(ULONG *p, LONG w, LONG h, const LONG *v, LONG ox, LONG oy)
{
    UBYTE m[256], t[256];
    UBYTE *dst[3];
    LONG i, c;
    dst[0] = lut_r; dst[1] = lut_g; dst[2] = lut_b;
    level_table(v, m);
    for (c = 0; c < 3; c++) {
        if (lv_cur && !level_neutral(lv_cur[c])) {
            level_table(lv_cur[c], t);
            for (i = 0; i < 256; i++)
                dst[c][i] = m[t[i]];
        } else
            memcpy(dst[c], m, 256);
    }
    run_lut(p, w, h, v, ox, oy);
}

static void run_invert(ULONG *p, LONG w, LONG h, const LONG *v, LONG ox, LONG oy)
{
    LONG i, n = w * h;
    for (i = 0; i < n; i++)
        p[i] ^= 0x00FFFFFF;
}

static void run_poster(ULONG *p, LONG w, LONG h, const LONG *v, LONG ox, LONG oy)
{
    LONG i, n = v[0] < 2 ? 2 : v[0];
    for (i = 0; i < 256; i++)
        lut_r[i] = clamp255(((i * (n - 1) + 127) / 255) * 255 / (n - 1));
    lut_all();
    run_lut(p, w, h, v, ox, oy);
}

/* Helligkeit wie Photoshop: (max + min) / 2 */
static ULONG lightness(ULONG c)
{
    ULONG r = (c >> 16) & 0xFF, g = (c >> 8) & 0xFF, b = c & 0xFF;
    ULONG mx = r > g ? (r > b ? r : b) : (g > b ? g : b);
    ULONG mn = r < g ? (r < b ? r : b) : (g < b ? g : b);
    return (mx + mn + 1) >> 1;
}

static ULONG luma(ULONG c)
{
    return (((c >> 16) & 0xFF) * 77 + ((c >> 8) & 0xFF) * 150 + (c & 0xFF) * 29) >> 8;
}

static void run_desat(ULONG *p, LONG w, LONG h, const LONG *v, LONG ox, LONG oy)
{
    LONG i, n = w * h;
    for (i = 0; i < n; i++) {
        ULONG l = lightness(p[i]);
        p[i] = (p[i] & 0xFF000000) | (l * 0x010101);
    }
}

static void run_thresh(ULONG *p, LONG w, LONG h, const LONG *v, LONG ox, LONG oy)
{
    LONG i, n = w * h;
    for (i = 0; i < n; i++)
        p[i] = (p[i] & 0xFF000000) | ((LONG)luma(p[i]) >= v[0] ? 0xFFFFFF : 0);
}

/* Farbton/Saettigung ueber HSL */
static float hue2rgb(float p, float q, float t)
{
    if (t < 0.0f) t += 1.0f;
    if (t > 1.0f) t -= 1.0f;
    if (t < 1.0f / 6.0f) return p + (q - p) * 6.0f * t;
    if (t < 0.5f) return q;
    if (t < 2.0f / 3.0f) return p + (q - p) * (2.0f / 3.0f - t) * 6.0f;
    return p;
}

/* exakt: ein Pixel ueber HSL */
static ULONG huesat_px(ULONG c, float dh, float sf, float lf)
{
    /* Maximum/Minimum ganzzahlig bestimmen: die 68881 rechnet intern mit
     * 80 Bit, ein float-Vergleich "mx == r" kann daher falsch ausgehen */
    LONG ri = (c >> 16) & 0xFF, gi = (c >> 8) & 0xFF, bi = c & 0xFF;
    LONG mxi = ri > gi ? (ri > bi ? ri : bi) : (gi > bi ? gi : bi);
    LONG mni = ri < gi ? (ri < bi ? ri : bi) : (gi < bi ? gi : bi);
    float r = ri / 255.0f, g = gi / 255.0f, b = bi / 255.0f;
    float mx = mxi / 255.0f, mn = mni / 255.0f;
    float hh = 0.0f, ss = 0.0f, ll = (mx + mn) * 0.5f, d = (mxi - mni) / 255.0f;
    if (mxi > mni) {
        ss = mxi + mni > 255 ? d / (2.0f - mx - mn) : d / (mx + mn);
        if (mxi == ri) hh = (g - b) / d + (gi < bi ? 6.0f : 0.0f);
        else if (mxi == gi) hh = (b - r) / d + 2.0f;
        else hh = (r - g) / d + 4.0f;
        hh *= 1.0f / 6.0f;
    }
    hh += dh;
    if (hh < 0.0f) hh += 1.0f;
    if (hh >= 1.0f) hh -= 1.0f;
    ss *= sf;
    if (ss > 1.0f) ss = 1.0f;
    if (ss <= 0.0f) {
        r = g = b = ll;
    } else {
        float q = ll < 0.5f ? ll * (1.0f + ss) : ll + ss - ll * ss, pp = 2.0f * ll - q;
        r = hue2rgb(pp, q, hh + 1.0f / 3.0f);
        g = hue2rgb(pp, q, hh);
        b = hue2rgb(pp, q, hh - 1.0f / 3.0f);
    }
    if (lf < 0.0f) {
        r *= 1.0f + lf; g *= 1.0f + lf; b *= 1.0f + lf;
    } else if (lf > 0.0f) {
        r += (1.0f - r) * lf; g += (1.0f - g) * lf; b += (1.0f - b) * lf;
    }
    return (c & 0xFF000000) | ((ULONG)clamp255((LONG)(r * 255.0f + 0.5f)) << 16)
         | ((ULONG)clamp255((LONG)(g * 255.0f + 0.5f)) << 8) | clamp255((LONG)(b * 255.0f + 0.5f));
}

/* Schnell: Ergebnis fuer ein 33^3-Gitter vorrechnen (Schritt 8), jedes Pixel
 * trilinear aus 8 Gitterpunkten - ohne Verzweigungen (teuer auf Emu68) */
#define HS_N   33
#define HS_N2  (HS_N * HS_N)
#define HS_N3  (HS_N * HS_N * HS_N)

/* Gitter bleibt erhalten, solange sich die Werte nicht aendern (Korrekturebenen
 * rufen das je Kachel auf) */
static LONG *hs_grid;
static ULONG *hs_pack;          /* Gitterpunkte gepackt 0x00RRGGBB (fuer Tetraeder) */

void filter_free(void)
{
    if (hs_grid)
        FreeVec(hs_grid);
    if (hs_pack)
        FreeVec(hs_pack);
    hs_grid = NULL;
    hs_pack = NULL;
}
static float hs_key[3] = { -999.0f, 0, 0 };

static void huesat_lut(ULONG *p, LONG n, float dh, float sf, float lf)
{
    LONG *lr, *lg, *lb;
    LONG i, ri, gi, bi;
    BOOL fresh = !hs_grid || (LONG)(hs_key[0] * 1e4f) != (LONG)(dh * 1e4f) ||
                 (LONG)(hs_key[1] * 1e4f) != (LONG)(sf * 1e4f) || (LONG)(hs_key[2] * 1e4f) != (LONG)(lf * 1e4f);
    if (!hs_grid && !(hs_grid = AllocVec(HS_N3 * 3 * sizeof(LONG), MEMF_ANY)))
        return;
    lr = hs_grid;
    lg = lr + HS_N3;
    lb = lg + HS_N3;
    hs_key[0] = dh; hs_key[1] = sf; hs_key[2] = lf;
    if (fresh)
    for (ri = 0, i = 0; ri < HS_N; ri++)
        for (gi = 0; gi < HS_N; gi++)
            for (bi = 0; bi < HS_N; bi++, i++) {
                ULONG v = huesat_px(0xFF000000 | ((ULONG)(ri * 8 > 255 ? 255 : ri * 8) << 16)
                                   | ((ULONG)(gi * 8 > 255 ? 255 : gi * 8) << 8)
                                   | (ULONG)(bi * 8 > 255 ? 255 : bi * 8), dh, sf, lf);
                lr[i] = ((v >> 16) & 0xFF) << 4;    /* 4 Nachkommabits */
                lg[i] = ((v >> 8) & 0xFF) << 4;
                lb[i] = (v & 0xFF) << 4;
            }
    if (fresh || !hs_pack) {
        if (!hs_pack && !(hs_pack = AllocVec(HS_N3 * 4, MEMF_ANY)))
            return;
        for (i = 0; i < HS_N3; i++)
            hs_pack[i] = ((ULONG)clamp255((lr[i] + 8) >> 4) << 16) |
                         ((ULONG)clamp255((lg[i] + 8) >> 4) << 8) | clamp255((lb[i] + 8) >> 4);
    }
    /* Tetraeder-Interpolation: 4 Eckpunkte, alle drei Kanaele gemeinsam
     * (R und B in den Feldern 0xFF00FF, G getrennt; Gewichte summieren zu 8) */
    for (i = 0; i < n; i++) {
        ULONG c = p[i], c0, c1, c2, c3, rb, gg;
        LONG r = (c >> 16) & 0xFF, g = (c >> 8) & 0xFF, b = c & 0xFF;
        LONG fr = r & 7, fg = g & 7, fb = b & 7, w0, w1, w2, w3;
        const ULONG *P = hs_pack + (r >> 3) * HS_N2 + (g >> 3) * HS_N + (b >> 3);
        c0 = P[0];
        c3 = P[HS_N2 + HS_N + 1];
        if (fr >= fg) {
            if (fg >= fb) {             /* r >= g >= b */
                c1 = P[HS_N2]; c2 = P[HS_N2 + HS_N];
                w0 = 8 - fr; w1 = fr - fg; w2 = fg - fb; w3 = fb;
            } else if (fr >= fb) {      /* r >= b > g */
                c1 = P[HS_N2]; c2 = P[HS_N2 + 1];
                w0 = 8 - fr; w1 = fr - fb; w2 = fb - fg; w3 = fg;
            } else {                    /* b > r >= g */
                c1 = P[1]; c2 = P[HS_N2 + 1];
                w0 = 8 - fb; w1 = fb - fr; w2 = fr - fg; w3 = fg;
            }
        } else {
            if (fr >= fb) {             /* g > r >= b */
                c1 = P[HS_N]; c2 = P[HS_N2 + HS_N];
                w0 = 8 - fg; w1 = fg - fr; w2 = fr - fb; w3 = fb;
            } else if (fg >= fb) {      /* g >= b > r */
                c1 = P[HS_N]; c2 = P[HS_N + 1];
                w0 = 8 - fg; w1 = fg - fb; w2 = fb - fr; w3 = fr;
            } else {                    /* b > g > r */
                c1 = P[1]; c2 = P[HS_N + 1];
                w0 = 8 - fb; w1 = fb - fg; w2 = fg - fr; w3 = fr;
            }
        }
        rb = (c0 & 0xFF00FF) * w0 + (c1 & 0xFF00FF) * w1 + (c2 & 0xFF00FF) * w2 + (c3 & 0xFF00FF) * w3;
        gg = (c0 & 0x00FF00) * w0 + (c1 & 0x00FF00) * w1 + (c2 & 0x00FF00) * w2 + (c3 & 0x00FF00) * w3;
        p[i] = (c & 0xFF000000) | (((rb + 0x040004) >> 3) & 0xFF00FF) | (((gg + 0x000400) >> 3) & 0x00FF00);
    }
}

static void run_huesat(ULONG *p, LONG w, LONG h, const LONG *v, LONG ox, LONG oy)
{
    float dh = v[0] / 360.0f, sf = 1.0f + v[1] / 100.0f, lf = v[2] / 100.0f;
    LONG i, n = w * h;
    if (!v[0] && !v[1] && !v[2])
        return;                 /* neutral: exakt unveraendert (das Gitter weicht um 1 ab) */
    /* Gitter (zwischengespeichert): ab einer Kachel lohnt es immer, weil es
     * fuer weitere Kacheln mit denselben Werten wiederverwendet wird */
    if (n >= 4096 || (hs_grid && (LONG)(hs_key[0] * 1e4f) == (LONG)(dh * 1e4f) &&
                      (LONG)(hs_key[1] * 1e4f) == (LONG)(sf * 1e4f) &&
                      (LONG)(hs_key[2] * 1e4f) == (LONG)(lf * 1e4f))) {
        huesat_lut(p, n, dh, sf, lf);
        return;
    }
    for (i = 0; i < n; i++)
        if (p[i] >> 24)
            p[i] = huesat_px(p[i], dh, sf, lf);
}

/* fuer BENCH: exakt gegen Gitter, Zeit und groesste Abweichung */
void bench_huesat(ULONG *buf, ULONG *tmp, LONG n, ULONG *t_exact, ULONG *t_lut, LONG *maxdev)
{
    LONG i, dev = 0;
    ULONG t;
    CopyMem(buf, tmp, n * 4);
    t = now_us();
    for (i = 0; i < n; i++)
        tmp[i] = huesat_px(tmp[i], 40 / 360.0f, 1.3f, 0.1f);
    *t_exact = now_us() - t;
    t = now_us();
    huesat_lut(buf, n, 40 / 360.0f, 1.3f, 0.1f);
    *t_lut = now_us() - t;
    for (i = 0; i < n; i++) {
        LONG sh;
        for (sh = 0; sh < 24; sh += 8) {
            LONG d = (LONG)((buf[i] >> sh) & 0xFF) - (LONG)((tmp[i] >> sh) & 0xFF);
            if (d < 0) d = -d;
            if (d > dev) dev = d;
        }
    }
    *maxdev = dev;
}

/* ---- Gradationskurven ---- */

Curve curves[4];

void curves_reset(void)
{
    LONG k;
    for (k = 0; k < 4; k++) {
        curves[k].n = 2;
        curves[k].x[0] = 0;   curves[k].y[0] = 0;
        curves[k].x[1] = 255; curves[k].y[1] = 255;
    }
}

/* natuerlicher kubischer Spline durch die Punkte -> Tabelle 0..255 */
void curve_table(const Curve *c, UBYTE *out)
{
    float m[CURVE_MAXPTS], u[CURVE_MAXPTS];
    LONG n = c->n, i, k;
    if (n < 2) {
        for (i = 0; i < 256; i++)
            out[i] = (UBYTE)i;
        return;
    }
    /* zweite Ableitungen (Tridiagonal-System, Raender = 0) */
    m[0] = u[0] = 0.0f;
    for (i = 1; i < n - 1; i++) {
        float hl = (float)(c->x[i] - c->x[i - 1]), hr = (float)(c->x[i + 1] - c->x[i]);
        float sig = hl / (hl + hr), p = sig * m[i - 1] + 2.0f;
        float d = (c->y[i + 1] - c->y[i]) / hr - (c->y[i] - c->y[i - 1]) / hl;
        m[i] = (sig - 1.0f) / p;
        u[i] = (6.0f * d / (hl + hr) - sig * u[i - 1]) / p;
    }
    m[n - 1] = 0.0f;
    for (i = n - 2; i >= 0; i--)
        m[i] = m[i] * m[i + 1] + u[i];
    k = 0;
    for (i = 0; i < 256; i++) {
        float v;
        if (i <= c->x[0])
            v = (float)c->y[0];
        else if (i >= c->x[n - 1])
            v = (float)c->y[n - 1];
        else {
            float h, a, b;
            while (k < n - 2 && i > c->x[k + 1])
                k++;
            h = (float)(c->x[k + 1] - c->x[k]);
            a = (c->x[k + 1] - i) / h;
            b = (i - c->x[k]) / h;
            v = a * c->y[k] + b * c->y[k + 1] +
                ((a * a * a - a) * m[k] + (b * b * b - b) * m[k + 1]) * h * h / 6.0f;
        }
        out[i] = clamp255((LONG)(v + 0.5f));
    }
}

static void run_curves(ULONG *p, LONG w, LONG h, const LONG *v, LONG ox, LONG oy)
{
    UBYTE t[4][256];
    LONG k, i;
    for (k = 0; k < 4; k++)
        curve_table(&curves[k], t[k]);
    /* erst der Kanal, dann die RGB-Gesamtkurve */
    for (i = 0; i < 256; i++) {
        lut_r[i] = t[0][t[1][i]];
        lut_g[i] = t[0][t[2][i]];
        lut_b[i] = t[0][t[3][i]];
    }
    run_lut(p, w, h, v, ox, oy);
}

/* ---- Unschaerfe (3 Box-Durchgaenge ~ Gauss), vormultipliziert ---- */

/* Box-Radien fuer Gauss mit sigma (Wells / Kovesi) */
static void gauss_boxes(float sigma, LONG *r)
{
    float wi = sqrtf(12.0f * sigma * sigma / 3.0f + 1.0f);
    LONG wl = (LONG)wi, wu, m, i;
    if (!(wl & 1)) wl--;
    wu = wl + 2;
    m = (LONG)((12.0f * sigma * sigma - 3 * wl * wl - 4 * 3 * wl - 3 * 3) / (-4.0f * wl - 4.0f) + 0.5f);
    for (i = 0; i < 3; i++)
        r[i] = ((i < m ? wl : wu) - 1) / 2;
}

/* Gauss in place; sigma in Pixeln */
static void gauss(ULONG *p, LONG w, LONG h, float sigma)
{
    LONG r[3], k;
    ULONG *tmp, *sums, *pad;
    if (sigma < 0.3f)
        return;
    gauss_boxes(sigma, r);
    tmp = AllocVec(w * h * 4, MEMF_ANY);
    sums = AllocVec(4 * w * sizeof(ULONG), MEMF_ANY);
    pad = AllocVec((w + 2 * (r[2] > r[0] ? r[2] : r[0]) + 2) * sizeof(ULONG), MEMF_ANY);
    if (tmp && sums && pad)
        for (k = 0; k < 3; k++) {
            if (r[k] < 1)
                continue;
            blur_h(p, tmp, w, h, r[k], pad);
            blur_v(tmp, p, w, h, r[k], sums);
        }
    if (tmp) FreeVec(tmp);
    if (sums) FreeVec(sums);
    if (pad) FreeVec(pad);
}

static LONG margin_gauss(const LONG *v) { return v[0] * 3 / 10 + 2; }

static void run_gauss(ULONG *p, LONG w, LONG h, const LONG *v, LONG ox, LONG oy)
{
    gauss(p, w, h, v[0] / 10.0f);
}

static LONG margin_unsharp(const LONG *v) { return v[1] * 3 / 10 + 2; }

static void run_unsharp(ULONG *p, LONG w, LONG h, const LONG *v, LONG ox, LONG oy)
{
    ULONG *bl = AllocVec(w * h * 4, MEMF_ANY);
    LONG i, n = w * h, amt = v[0] * 256 / 100, th = v[2];
    if (!bl)
        return;
    CopyMem(p, bl, n * 4);
    gauss(bl, w, h, v[1] / 10.0f);
    for (i = 0; i < n; i++) {
        ULONG o = p[i], b = bl[i], a = o >> 24, out = o & 0xFF000000;
        LONG sh;
        for (sh = 0; sh < 24; sh += 8) {
            LONG c = (o >> sh) & 0xFF, d = c - (LONG)((b >> sh) & 0xFF);
            if ((d < 0 ? -d : d) >= th)
                c += (d * amt) >> 8;
            if (c < 0) c = 0;
            if (c > (LONG)a) c = a;     /* vormultipliziert: Kanal <= Alpha */
            out |= (ULONG)c << sh;
        }
        p[i] = out;
    }
    FreeVec(bl);
}

/* ---- Rauschen ---- */

static ULONG rng;

static ULONG xorshift(void)
{
    rng ^= rng << 13;
    rng ^= rng >> 17;
    rng ^= rng << 5;
    return rng;
}

static void run_noise(ULONG *p, LONG w, LONG h, const LONG *v, LONG ox, LONG oy)
{
    LONG x, y, a = v[0] * 255 / 100;
    for (y = 0; y < h; y++) {
        /* je Dokumentzeile gleicher Startwert: Vorschau bleibt ruhig */
        rng = 0x9E3779B9u ^ (ULONG)(oy + y) * 2654435761u;
        for (x = 0; x < w; x++) {
            ULONG c = p[y * w + x], out = c & 0xFF000000;
            LONG sh;
            if (!(c >> 24))
                continue;
            for (sh = 0; sh < 24; sh += 8) {
                LONG n = (LONG)(xorshift() % (ULONG)(2 * a + 1)) - a;
                out |= (ULONG)clamp255((LONG)((c >> sh) & 0xFF) + n) << sh;
            }
            p[y * w + x] = out;
        }
    }
}

/* ---- Relief ---- */

static LONG margin_emboss(const LONG *v) { return v[1] + 1; }

static void run_emboss(ULONG *p, LONG w, LONG h, const LONG *v, LONG ox, LONG oy)
{
    float ang = v[0] * 3.14159265f / 180.0f;
    LONG dx = (LONG)floorf(cosf(ang) * v[1] + 0.5f), dy = (LONG)floorf(-sinf(ang) * v[1] + 0.5f);
    LONG x, y, amt = v[2];
    UBYTE *l = AllocVec(w * h, MEMF_ANY);
    if (!l)
        return;
    for (x = 0; x < w * h; x++)
        l[x] = (UBYTE)luma(p[x]);
    for (y = 0; y < h; y++)
        for (x = 0; x < w; x++) {
            LONG x1 = x + dx, y1 = y + dy, x2 = x - dx, y2 = y - dy;
            LONG a, b, g;
            if (x1 < 0) x1 = 0;
            if (x1 >= w) x1 = w - 1;
            if (y1 < 0) y1 = 0;
            if (y1 >= h) y1 = h - 1;
            if (x2 < 0) x2 = 0;
            if (x2 >= w) x2 = w - 1;
            if (y2 < 0) y2 = 0;
            if (y2 >= h) y2 = h - 1;
            a = l[y1 * w + x1];
            b = l[y2 * w + x2];
            g = clamp255(128 + (a - b) * amt / 100);
            p[y * w + x] = (p[y * w + x] & 0xFF000000) | ((ULONG)g * 0x010101);
        }
    FreeVec(l);
}

/* ---- Mosaik (vormultipliziert, Zellen am Dokumentursprung ausgerichtet) ---- */

static LONG margin_mosaic(const LONG *v) { return v[0]; }

static void run_mosaic(ULONG *p, LONG w, LONG h, const LONG *v, LONG ox, LONG oy)
{
    LONG c = v[0], cy0, cx0;
    for (cy0 = -((oy % c + c) % c); cy0 < h; cy0 += c)
        for (cx0 = -((ox % c + c) % c); cx0 < w; cx0 += c) {
            LONG x0 = cx0 < 0 ? 0 : cx0, y0 = cy0 < 0 ? 0 : cy0;
            LONG x1 = cx0 + c > w ? w : cx0 + c, y1 = cy0 + c > h ? h : cy0 + c;
            ULONG sa = 0, sr = 0, sg = 0, sb = 0, n = (x1 - x0) * (y1 - y0), avg;
            LONG x, y;
            for (y = y0; y < y1; y++)
                for (x = x0; x < x1; x++) {
                    ULONG q = p[y * w + x];
                    sa += q >> 24; sr += (q >> 16) & 0xFF; sg += (q >> 8) & 0xFF; sb += q & 0xFF;
                }
            avg = ((sa / n) << 24) | ((sr / n) << 16) | ((sg / n) << 8) | (sb / n);
            for (y = y0; y < y1; y++)
                for (x = x0; x < x1; x++)
                    p[y * w + x] = avg;
        }
}

/* ---- Bewegungsunschaerfe: Mittel entlang einer Linie (vormultipliziert) ---- */

static LONG margin_motion(const LONG *v) { return v[1] / 2 + 2; }

static void run_motion(ULONG *p, LONG w, LONG h, const LONG *v, LONG ox, LONG oy)
{
    float ang = v[0] * 3.14159265f / 180.0f;
    LONG d = v[1], n = d + 1, k, x, y;
    LONG *ofx = AllocVec(n * sizeof(LONG), MEMF_ANY), *ofy = AllocVec(n * sizeof(LONG), MEMF_ANY);
    ULONG *src = AllocVec(w * h * 4, MEMF_ANY);
    if (ofx && ofy && src) {
        for (k = 0; k < n; k++) {
            float t = k - d * 0.5f;
            ofx[k] = (LONG)floorf(cosf(ang) * t + 0.5f);
            ofy[k] = (LONG)floorf(-sinf(ang) * t + 0.5f);
        }
        CopyMem(p, src, w * h * 4);
        for (y = 0; y < h; y++)
            for (x = 0; x < w; x++) {
                ULONG sa = 0, sr = 0, sg = 0, sb = 0;
                for (k = 0; k < n; k++) {
                    LONG sx = x + ofx[k], sy = y + ofy[k];
                    ULONG q;
                    if (sx < 0) sx = 0;
                    if (sx >= w) sx = w - 1;
                    if (sy < 0) sy = 0;
                    if (sy >= h) sy = h - 1;
                    q = src[sy * w + sx];
                    sa += q >> 24; sr += (q >> 16) & 0xFF; sg += (q >> 8) & 0xFF; sb += q & 0xFF;
                }
                p[y * w + x] = ((sa / n) << 24) | ((sr / n) << 16) | ((sg / n) << 8) | (sb / n);
            }
    }
    if (ofx) FreeVec(ofx);
    if (ofy) FreeVec(ofy);
    if (src) FreeVec(src);
}

/* ---- Box Blur ---- */

static LONG margin_box(const LONG *v) { return v[0] + 1; }

static void run_box(ULONG *p, LONG w, LONG h, const LONG *v, LONG ox, LONG oy)
{
    LONG r = v[0];
    ULONG *tmp = AllocVec(w * h * 4, MEMF_ANY), *sums = AllocVec(4 * w * sizeof(ULONG), MEMF_ANY);
    ULONG *pad = AllocVec((w + 2 * r + 2) * sizeof(ULONG), MEMF_ANY);
    if (tmp && sums && pad) {
        blur_h(p, tmp, w, h, r, pad);
        blur_v(tmp, p, w, h, r, sums);
    }
    if (tmp) FreeVec(tmp);
    if (sums) FreeVec(sums);
    if (pad) FreeVec(pad);
}

/* ---- Median je Kanal (Histogramm, gleitend je Zeile) ---- */

static LONG margin_median(const LONG *v) { return v[0] + 1; }

static void run_median(ULONG *p, LONG w, LONG h, const LONG *v, LONG ox, LONG oy)
{
    LONG r = v[0], x, y, sh, half = ((2 * r + 1) * (2 * r + 1)) / 2;
    ULONG *src = AllocVec(w * h * 4, MEMF_ANY);
    if (!src)
        return;
    CopyMem(p, src, w * h * 4);
    for (sh = 0; sh < 32; sh += 8)
        for (y = 0; y < h; y++) {
            UWORD hist[256];
            LONG i, j, med = 0, below = 0;     /* below = Anzahl Werte < med */
            memset(hist, 0, sizeof(hist));
            /* Fenster fuer x = 0 (Rand wiederholt) */
            for (j = -r; j <= r; j++) {
                LONG yy = y + j < 0 ? 0 : y + j >= h ? h - 1 : y + j;
                for (i = -r; i <= r; i++) {
                    LONG xx = i < 0 ? 0 : i >= w ? w - 1 : i;
                    hist[(src[yy * w + xx] >> sh) & 0xFF]++;
                }
            }
            for (x = 0; x < w; x++) {
                if (x > 0) {
                    LONG xo = x - r - 1 < 0 ? 0 : x - r - 1, xn = x + r >= w ? w - 1 : x + r;
                    for (j = -r; j <= r; j++) {
                        LONG yy = y + j < 0 ? 0 : y + j >= h ? h - 1 : y + j;
                        LONG a = (src[yy * w + xo] >> sh) & 0xFF, b = (src[yy * w + xn] >> sh) & 0xFF;
                        hist[a]--;
                        if (a < med) below--;
                        hist[b]++;
                        if (b < med) below++;
                    }
                }
                /* Median nachfuehren */
                while (below > half) {
                    med--;
                    below -= hist[med];
                }
                while (below + hist[med] <= half) {
                    below += hist[med];
                    med++;
                }
                p[y * w + x] = (p[y * w + x] & ~(0xFFUL << sh)) | ((ULONG)med << sh);
            }
        }
    FreeVec(src);
    /* vormultipliziert: Kanaele duerfen Alpha nicht uebersteigen */
    for (x = 0; x < w * h; x++) {
        ULONG q = p[x], a = q >> 24, r2 = (q >> 16) & 0xFF, g = (q >> 8) & 0xFF, b = q & 0xFF;
        if (r2 > a) r2 = a;
        if (g > a) g = a;
        if (b > a) b = a;
        p[x] = (a << 24) | (r2 << 16) | (g << 8) | b;
    }
}

/* ---- Scharfzeichnen (3x3) ---- */

static LONG margin_one(const LONG *v) { return 1; }

static void sharpen3(ULONG *p, LONG w, LONG h, LONG k)
{
    /* Kern in Sechzehnteln: Nachbarn -k, Mitte 16 + 4k (Summe 1) */
    ULONG *src = AllocVec(w * h * 4, MEMF_ANY);
    LONG x, y;
    if (!src)
        return;
    CopyMem(p, src, w * h * 4);
    for (y = 0; y < h; y++)
        for (x = 0; x < w; x++) {
            ULONG c = src[y * w + x], u = src[(y > 0 ? y - 1 : y) * w + x], d = src[(y < h - 1 ? y + 1 : y) * w + x];
            ULONG l = src[y * w + (x > 0 ? x - 1 : x)], r = src[y * w + (x < w - 1 ? x + 1 : x)];
            ULONG a = c >> 24, out = c & 0xFF000000;
            LONG sh;
            for (sh = 0; sh < 24; sh += 8) {
                LONG v = ((LONG)((c >> sh) & 0xFF) * (16 + 4 * k) -
                          k * ((LONG)((u >> sh) & 0xFF) + (LONG)((d >> sh) & 0xFF) +
                               (LONG)((l >> sh) & 0xFF) + (LONG)((r >> sh) & 0xFF))) / 16;
                if (v < 0) v = 0;
                if (v > (LONG)a) v = a;
                out |= (ULONG)v << sh;
            }
            p[y * w + x] = out;
        }
    FreeVec(src);
}

static void run_sharpen(ULONG *p, LONG w, LONG h, const LONG *v, LONG ox, LONG oy)
{
    sharpen3(p, w, h, v[0]);
}

/* ---- Hochpass: 128 + (Bild - Weichzeichnung), Alpha bleibt ---- */

static LONG margin_highpass(const LONG *v) { return v[0] * 3 / 10 + 2; }

static void run_highpass(ULONG *p, LONG w, LONG h, const LONG *v, LONG ox, LONG oy)
{
    ULONG *bl = AllocVec(w * h * 4, MEMF_ANY);
    LONG i, n = w * h;
    if (!bl)
        return;
    CopyMem(p, bl, n * 4);
    to_premul(bl, n);
    gauss(bl, w, h, v[0] / 10.0f);
    from_premul(bl, n);
    for (i = 0; i < n; i++) {
        ULONG o = p[i], b = bl[i], out = o & 0xFF000000;
        LONG sh;
        for (sh = 0; sh < 24; sh += 8)
            out |= (ULONG)clamp255(128 + (LONG)((o >> sh) & 0xFF) - (LONG)((b >> sh) & 0xFF)) << sh;
        p[i] = out;
    }
    FreeVec(bl);
}

/* ---- Konturen finden: Sobel je Kanal, invertiert ---- */

static void run_edges(ULONG *p, LONG w, LONG h, const LONG *v, LONG ox, LONG oy)
{
    ULONG *src = AllocVec(w * h * 4, MEMF_ANY);
    LONG x, y;
    if (!src)
        return;
    CopyMem(p, src, w * h * 4);
    for (y = 0; y < h; y++) {
        LONG ym = y > 0 ? y - 1 : y, yp = y < h - 1 ? y + 1 : y;
        for (x = 0; x < w; x++) {
            LONG xm = x > 0 ? x - 1 : x, xp = x < w - 1 ? x + 1 : x, sh;
            ULONG out = src[y * w + x] & 0xFF000000;
            for (sh = 0; sh < 24; sh += 8) {
#define C(xx, yy) ((LONG)((src[(yy) * w + (xx)] >> sh) & 0xFF))
                LONG gx = C(xp, ym) + 2 * C(xp, y) + C(xp, yp) - C(xm, ym) - 2 * C(xm, y) - C(xm, yp);
                LONG gy = C(xm, yp) + 2 * C(x, yp) + C(xp, yp) - C(xm, ym) - 2 * C(x, ym) - C(xp, ym);
#undef C
                LONG m = ((gx < 0 ? -gx : gx) + (gy < 0 ? -gy : gy)) / 2;
                out |= (ULONG)clamp255(255 - m) << sh;
            }
            p[y * w + x] = out;
        }
    }
    FreeVec(src);
}

/* ---- Amiga: Farben reduzieren ---- */

static QPalette q_last;
static LONG q_shown;            /* Anzahl in der Anzeige */
static BOOL q_force_fixed;      /* naechster Dialog: Palette "Fixed" */

static void opts_from(const LONG *v, QuantOpts *o)
{
    o->palmode = v[0];
    o->mode = v[1];
    o->ncolors = v[2];
    o->dither = v[3];
    o->amount = v[4];
    o->optimize = v[5];
    o->fixed = NULL;
    if (o->palmode == QP_FIXED) {
        /* vorgegebene Palette, sonst die aktuelle des Dokuments */
        o->fixed = doc->fixpal ? doc->fixpal : doc->qpal;
        if (!o->fixed)
            o->palmode = QP_ADAPTIVE;
    }
}

static void run_quant(ULONG *p, LONG w, LONG h, const LONG *v, LONG ox, LONG oy)
{
    QuantOpts o;
    opts_from(v, &o);
    if (!quant_palette_img(p, w, h, &o, &q_last))
        return;
    quant_map(p, w, h, w, &o, &q_last, NULL);
    q_shown = q_last.mode == QM_EHB ? 64 : q_last.n;
}

static Filter *cur;

static BOOL quant_dialog(void (*prev)(void))
{
    LONG *v = cur->val;
    DlgSlider ds[7] = {
        { "Palette:", 0, DLG_CHOICE, DLG_CHOICE, "Adaptive|OCS 12-bit|MagicWB|Grayscale|Fixed", 1 },
        { "Mode:", 0, DLG_CHOICE, DLG_CHOICE, "Normal|EHB|HAM6|HAM8", 1 },
        { "Colors:", 0, 2, 256, "", 1 },
        { "Dither:", 0, DLG_CHOICE, DLG_CHOICE, "None|Floyd-Steinberg|Atkinson|Ordered", 1 },
        { "Amount:", 0, 0, 100, "%", 1 },
        { "Optimize Palette", 0, DLG_CHECK, DLG_CHECK, "", 1 },
        { "Palette", 0, DLG_PALETTE, DLG_PALETTE, "", 1 },
    };
    LONG i;
    BOOL ok;
    /* Vorgabe: letzte Reduktion dieses Dokuments, sonst Farbtiefe aus New Document */
    if (doc->qpal) {
        for (i = 0; i < 6; i++)
            v[i] = doc->qopt[i];
    } else if (doc->colors) {
        v[1] = doc->colors == -6 ? QM_HAM6 : doc->colors == -8 ? QM_HAM8 : doc->colors == 64 ? QM_EHB : QM_NORMAL;
        if (doc->colors > 0)
            v[2] = doc->colors;
        v[0] = doc->colors > 0 && doc->colors <= 32 ? QP_OCS : QP_ADAPTIVE;
    }
    if (q_force_fixed) {
        v[0] = QP_FIXED;
        v[1] = QM_NORMAL;
        q_force_fixed = FALSE;
    }
    for (i = 0; i < 6; i++)
        ds[i].val = &v[i];
    ds[6].val = &q_shown;
    ui_dialog_palette(q_last.col, &q_shown);
    ok = dialog_run("Reduce Colors", ds, 7, prev);
    ui_dialog_palette(NULL, NULL);
    return ok;
}

/* nach dem Anwenden: Palette am Dokument (fuer den IFF-Export) */
static void quant_store(void)
{
    LONG i;
    if (!doc->qpal && !(doc->qpal = AllocVec(sizeof(QPalette), MEMF_ANY)))
        return;
    *(QPalette *)doc->qpal = q_last;
    for (i = 0; i < 6; i++)
        doc->qopt[i] = cur->val[i];
    doc->colors = q_last.mode == QM_HAM6 ? -6 : q_last.mode == QM_HAM8 ? -8 :
                  q_last.mode == QM_EHB ? 64 : q_last.n;
}

/* Reduce Colors mit der eben geladenen Palette oeffnen */
void filter_reduce_fixed(void)
{
    q_force_fixed = TRUE;
    filter_command(CMD_FLT_QUANT);
    q_force_fixed = FALSE;
}

/* ---- Tabelle aller Korrekturen und Filter ---- */

/* ---- Histogramm fuer Levels/Curves: 0 = RGB (alle drei Kanaele), 1..3 = R, G, B ---- */

ULONG hist[4][256];

static void hist_clear(void)
{
    memset(hist, 0, sizeof(hist));
}

/* n Pixel zaehlen; premul: Komposit (vorher entmultiplizieren) */
static void hist_add(const ULONG *p, const UBYTE *sel, LONG n, BOOL premul, BOOL any_alpha)
{
    LONG i;
    for (i = 0; i < n; i++) {
        ULONG c = p[i], a = c >> 24, r = (c >> 16) & 0xFF, g = (c >> 8) & 0xFF, b = c & 0xFF;
        if ((sel && !sel[i]) || (!a && !any_alpha))
            continue;
        if (premul && a && a < 255) {
            r = r * 255 / a; g = g * 255 / a; b = b * 255 / a;
            if (r > 255) r = 255;
            if (g > 255) g = 255;
            if (b > 255) b = 255;
        }
        hist[0][r]++; hist[0][g]++; hist[0][b]++;
        hist[1][r]++; hist[2][g]++; hist[3][b]++;
    }
}

/* Filter: Originalpixel der aktiven Ebene (bzw. Maske) im Bearbeitungsbereich */
static void hist_layer(void)
{
    ULONG *row = AllocVec((fl_x1 - fl_x0) * 4, MEMF_ANY);
    LONG y;
    hist_clear();
    if (!row)
        return;
    for (y = fl_y0; y < fl_y1; y++) {
        read_row(fl_x0, y, fl_x1 - fl_x0, row);
        hist_add(row, doc->hassel ? doc->sel + y * doc->w + fl_x0 : NULL, fl_x1 - fl_x0, FALSE,
                 doc_target_is_mask());
    }
    FreeVec(row);
}

/* Korrekturebene: Komposit darunter (sonst das ganze Bild) */
static void hist_below(void)
{
    const ULONG *src = doc->bcache && doc->bcache_upto == doc->active ? doc->bcache : doc->flat;
    LONG y;
    hist_clear();
    if (!src)
        return;
    for (y = 0; y < doc->h; y++)
        hist_add(src + y * doc->w, doc->hassel ? doc->sel + y * doc->w : NULL, doc->w, TRUE, FALSE);
}

static BOOL levels_custom(void (*prev)(void))
{
    hist_layer();
    return levels_dialog(cur->val, levels_ch, prev);
}

static BOOL curves_custom(void (*prev)(void))
{
    hist_layer();
    return curves_dialog(prev);
}

/* ==== Korrekturen ab 0.8 (Photoshop: Image > Adjustments) ====
 * Alle rechnen auf ARGB straight; Werte 0..5 = AdjInfo.v, 6.. = AdjInfo.x.
 * Pro Pixel ganzzahlig (Gleitkomma -> Ganzzahl ist auf dem 68k langsam),
 * Tabellen werden nur bei geaenderten Werten neu gebaut. */

#define LUMA(r, g, b) (((r) * 77 + (g) * 150 + (b) * 29) >> 8)

static UBYTE srgb_tab_ok;
static UWORD s2l[256];          /* sRGB -> linear, 0..4095 */
static UBYTE l2s[4096];         /* linear -> sRGB */

static void srgb_tables(void)
{
    LONG i;
    if (srgb_tab_ok)
        return;
    for (i = 0; i < 256; i++) {
        float c = i / 255.0f;
        c = c <= 0.04045f ? c / 12.92f : powf((c + 0.055f) / 1.055f, 2.4f);
        s2l[i] = (UWORD)(c * 4095.0f + 0.5f);
    }
    for (i = 0; i < 4096; i++) {
        float c = i / 4095.0f;
        c = c <= 0.0031308f ? c * 12.92f : 1.055f * powf(c, 1.0f / 2.4f) - 0.055f;
        l2s[i] = clamp255((LONG)(c * 255.0f + 0.5f));
    }
    srgb_tab_ok = 1;
}

/* HSL (h 0..359, s 0..255, l 0..255) -> RGB */
static ULONG hsl_rgb(LONG h, LONG s, LONG l)
{
    LONG q = l < 128 ? l * (255 + s) / 255 : l + s - l * s / 255, p = 2 * l - q, k, c[3];
    for (k = 0; k < 3; k++) {
        LONG t = h + (k == 0 ? 120 : k == 1 ? 0 : -120), v;
        while (t < 0) t += 360;
        while (t >= 360) t -= 360;
        if (t < 60) v = p + (q - p) * t / 60;
        else if (t < 180) v = q;
        else if (t < 240) v = p + (q - p) * (240 - t) / 60;
        else v = p;
        c[k] = clamp255(v);
    }
    return ((ULONG)c[0] << 16) | ((ULONG)c[1] << 8) | (ULONG)c[2];
}

/* --- Exposure: Belichtung (Blenden), Versatz, Gamma; linear gerechnet wie Photoshop --- */
static void run_exposure(ULONG *p, LONG w, LONG h, const LONG *v, LONG ox, LONG oy)
{
    static LONG kv[3] = { -99999 };
    static UBYTE lut[256];
    LONG i, n = w * h;
    if (kv[0] != v[0] || kv[1] != v[1] || kv[2] != v[2]) {
        float m = powf(2.0f, v[0] / 100.0f), off = v[1] / 100.0f, ig = 100.0f / (v[2] > 0 ? v[2] : 1);
        srgb_tables();
        for (i = 0; i < 256; i++) {
            float c = s2l[i] / 4095.0f * m + off;
            LONG k;
            if (c < 0.0f) c = 0.0f;
            if (c > 1.0f) c = 1.0f;
            c = powf(c, ig);
            k = (LONG)(c * 4095.0f + 0.5f);
            lut[i] = l2s[k < 0 ? 0 : k > 4095 ? 4095 : k];
        }
        kv[0] = v[0]; kv[1] = v[1]; kv[2] = v[2];
    }
    for (i = 0; i < n; i++) {
        ULONG c = p[i];
        p[i] = (c & 0xFF000000) | ((ULONG)lut[(c >> 16) & 0xFF] << 16) |
               ((ULONG)lut[(c >> 8) & 0xFF] << 8) | lut[c & 0xFF];
    }
}

/* --- Vibrance: wenig gesaettigte Farben staerker, dann Saturation gleichmaessig --- */
static void run_vibrance(ULONG *p, LONG w, LONG h, const LONG *v, LONG ox, LONG oy)
{
    LONG i, n = w * h, vib = v[0], sat = 256 + v[1] * 256 / 100;
    for (i = 0; i < n; i++) {
        ULONG c = p[i];
        LONG r = (c >> 16) & 0xFF, g = (c >> 8) & 0xFF, b = c & 0xFF, l, mx, mn, s, f;
        if (!(c >> 24))
            continue;
        mx = r > g ? (r > b ? r : b) : (g > b ? g : b);
        mn = r < g ? (r < b ? r : b) : (g < b ? g : b);
        s = mx ? (mx - mn) * 256 / mx : 0;              /* Saettigung 0..256 */
        /* Vibrance: Faktor um so groesser, je weniger gesaettigt */
        f = 256 + vib * (256 - s) / 100;
        f = f * sat >> 8;
        if (f == 256)
            continue;
        l = LUMA(r, g, b);
        r = clamp255(l + ((r - l) * f >> 8));
        g = clamp255(l + ((g - l) * f >> 8));
        b = clamp255(l + ((b - l) * f >> 8));
        p[i] = (c & 0xFF000000) | ((ULONG)r << 16) | ((ULONG)g << 8) | (ULONG)b;
    }
}

/* --- Color Balance: Tiefen/Mitten/Lichter je Kanal (Gewichte wie GIMP), optional
 * Luminanz erhalten. Werte: 1-3 Tiefen, 5-7 Mitten, 9-11 Lichter, 12 Luminanz --- */
static void run_colorbal(ULONG *p, LONG w, LONG h, const LONG *v, LONG ox, LONG oy)
{
    static LONG kv[9] = { -99999 };
    static UBYTE lut[3][256];
    LONG i, k, n = w * h;
    if (memcmp(kv, v + 1, sizeof(LONG) * 3) || memcmp(kv + 3, v + 5, sizeof(LONG) * 3) ||
        memcmp(kv + 6, v + 9, sizeof(LONG) * 3)) {
        for (k = 0; k < 3; k++)
            for (i = 0; i < 256; i++) {
                float l = i / 255.0f, a = 0.25f, b = 0.333f, sc = 0.7f, o;
                float ws = (l - b) / -a + 0.5f, wm1 = (l - b) / a + 0.5f, wm2 = (l + b - 1.0f) / -a + 0.5f;
                float wh = (l + b - 1.0f) / a + 0.5f;
                ws = ws < 0 ? 0 : ws > 1 ? 1 : ws;
                wm1 = wm1 < 0 ? 0 : wm1 > 1 ? 1 : wm1;
                wm2 = wm2 < 0 ? 0 : wm2 > 1 ? 1 : wm2;
                wh = wh < 0 ? 0 : wh > 1 ? 1 : wh;
                o = l + v[1 + k] / 100.0f * ws * sc + v[5 + k] / 100.0f * wm1 * wm2 * sc +
                    v[9 + k] / 100.0f * wh * sc;
                lut[k][i] = clamp255((LONG)(o * 255.0f + 0.5f));
            }
        memcpy(kv, v + 1, sizeof(LONG) * 3);
        memcpy(kv + 3, v + 5, sizeof(LONG) * 3);
        memcpy(kv + 6, v + 9, sizeof(LONG) * 3);
    }
    for (i = 0; i < n; i++) {
        ULONG c = p[i];
        LONG r = (c >> 16) & 0xFF, g = (c >> 8) & 0xFF, b = c & 0xFF;
        LONG nr = lut[0][r], ng = lut[1][g], nb = lut[2][b];
        if (v[12]) {
            /* HSL-Helligkeit (max+min)/2 des Originals erhalten */
            LONG lo = ((r > g ? (r > b ? r : b) : (g > b ? g : b)) + (r < g ? (r < b ? r : b) : (g < b ? g : b))) / 2;
            LONG ln = ((nr > ng ? (nr > nb ? nr : nb) : (ng > nb ? ng : nb)) +
                       (nr < ng ? (nr < nb ? nr : nb) : (ng < nb ? ng : nb))) / 2;
            if (ln > lo && ln > 0) {
                nr = nr * lo / ln; ng = ng * lo / ln; nb = nb * lo / ln;
            } else if (ln < lo && ln < 255) {
                nr += (255 - nr) * (lo - ln) / (255 - ln);
                ng += (255 - ng) * (lo - ln) / (255 - ln);
                nb += (255 - nb) * (lo - ln) / (255 - ln);
            }
        }
        p[i] = (c & 0xFF000000) | ((ULONG)nr << 16) | ((ULONG)ng << 8) | (ULONG)nb;
    }
}

/* --- Black & White: Grau aus Rot/Gelb/Gruen/Cyan/Blau/Magenta-Anteilen (in %),
 * optional getoent. Werte 0-5 Farben, 6 Tint, 7 Farbton, 8 Saettigung --- */
static void run_bw(ULONG *p, LONG w, LONG h, const LONG *v, LONG ox, LONG oy)
{
    LONG i, n = w * h;
    for (i = 0; i < n; i++) {
        ULONG c = p[i];
        LONG r = (c >> 16) & 0xFF, g = (c >> 8) & 0xFF, b = c & 0xFF, mx, md, mn, wp, ws, y;
        /* Primaerfarbe = groesster Kanal, Sekundaerfarbe = Mischung der zwei groessten */
        if (r >= g && r >= b) {
            mx = r; wp = v[0];
            if (g >= b) { md = g; mn = b; ws = v[1]; } else { md = b; mn = g; ws = v[5]; }
        } else if (g >= b) {
            mx = g; wp = v[2];
            if (r >= b) { md = r; mn = b; ws = v[1]; } else { md = b; mn = r; ws = v[3]; }
        } else {
            mx = b; wp = v[4];
            if (g >= r) { md = g; mn = r; ws = v[3]; } else { md = r; mn = g; ws = v[5]; }
        }
        y = clamp255(mn + ((md - mn) * ws + (mx - md) * wp) / 100);
        if (v[6] && v[8])
            p[i] = (c & 0xFF000000) | hsl_rgb(v[7], v[8] * 255 / 100, y);
        else
            p[i] = (c & 0xFF000000) | ((ULONG)y * 0x010101);
    }
}

/* --- Photo Filter: Farbe multiplizieren, mit Dichte mischen, Luminanz erhalten --- */
static void run_photoflt(ULONG *p, LONG w, LONG h, const LONG *v, LONG ox, LONG oy)
{
    LONG i, n = w * h, cr = (v[0] >> 16) & 0xFF, cg = (v[0] >> 8) & 0xFF, cb = v[0] & 0xFF, d = v[1] * 256 / 100;
    for (i = 0; i < n; i++) {
        ULONG c = p[i];
        LONG r = (c >> 16) & 0xFF, g = (c >> 8) & 0xFF, b = c & 0xFF, nr, ng, nb;
        nr = r + (((r * cr + 127) / 255 - r) * d >> 8);
        ng = g + (((g * cg + 127) / 255 - g) * d >> 8);
        nb = b + (((b * cb + 127) / 255 - b) * d >> 8);
        if (v[2]) {
            LONG lo = LUMA(r, g, b), ln = LUMA(nr, ng, nb);
            if (ln > 0) {
                nr = nr * lo / ln; ng = ng * lo / ln; nb = nb * lo / ln;
            } else
                nr = ng = nb = lo;
        }
        p[i] = (c & 0xFF000000) | ((ULONG)clamp255(nr) << 16) | ((ULONG)clamp255(ng) << 8) | clamp255(nb);
    }
}

/* --- Channel Mixer: je Ausgabekanal R/G/B/Konstante in %, optional einfarbig.
 * Werte: 1-4 Rot, 6-9 Gruen, 11-14 Blau, 15 Monochrome --- */
static void run_chmix(ULONG *p, LONG w, LONG h, const LONG *v, LONG ox, LONG oy)
{
    LONG i, n = w * h, k, m[3][4];
    for (k = 0; k < 3; k++) {
        const LONG *s = v + (v[15] ? 1 : 1 + k * 5);    /* Monochrome: Rot-Zeile fuer alle */
        m[k][0] = s[0] * 256 / 100;
        m[k][1] = s[1] * 256 / 100;
        m[k][2] = s[2] * 256 / 100;
        m[k][3] = s[3] * 255 * 256 / 100;
    }
    for (i = 0; i < n; i++) {
        ULONG c = p[i];
        LONG r = (c >> 16) & 0xFF, g = (c >> 8) & 0xFF, b = c & 0xFF, o[3];
        for (k = 0; k < 3; k++)
            o[k] = clamp255((r * m[k][0] + g * m[k][1] + b * m[k][2] + m[k][3] + 128) >> 8);
        p[i] = (c & 0xFF000000) | ((ULONG)o[0] << 16) | ((ULONG)o[1] << 8) | (ULONG)o[2];
    }
}

/* --- Gradient Map: Helligkeit -> Verlauf Farbe 1 .. Farbe 2 (optional umgekehrt) --- */
static void run_gradmap(ULONG *p, LONG w, LONG h, const LONG *v, LONG ox, LONG oy)
{
    ULONG lut[256], c0 = v[2] ? (ULONG)v[1] : (ULONG)v[0], c1 = v[2] ? (ULONG)v[0] : (ULONG)v[1];
    LONG i, n = w * h;
    for (i = 0; i < 256; i++)
        lut[i] = lerp_px(c0 & 0xFFFFFF, c1 & 0xFFFFFF, i) & 0xFFFFFF;
    for (i = 0; i < n; i++) {
        ULONG c = p[i];
        p[i] = (c & 0xFF000000) | lut[LUMA((c >> 16) & 0xFF, (c >> 8) & 0xFF, c & 0xFF)];
    }
}

/* --- Fuellebenen: erzeugen Pixel statt sie zu veraendern (ox, oy: Lage im Dokument) --- */
static void run_fillsolid(ULONG *p, LONG w, LONG h, const LONG *v, LONG ox, LONG oy)
{
    ULONG c = 0xFF000000 | ((ULONG)v[0] & 0xFFFFFF);
    LONG i, n = w * h;
    for (i = 0; i < n; i++)
        p[i] = c;
}

/* Verlauf ueber die ganze Arbeitsflaeche: v 0 Farbe 1, 1 Farbe 2, 2 Winkel, 3 Skalierung %,
 * 4 radial, 5 umgekehrt. Linear in 16.16 Festkomma, radial mit schrittweiser Wurzel */
static void run_fillgrad(ULONG *p, LONG w, LONG h, const LONG *v, LONG ox, LONG oy)
{
    ULONG lut[256], c0 = v[5] ? (ULONG)v[1] : (ULONG)v[0], c1 = v[5] ? (ULONG)v[0] : (ULONG)v[1];
    LONG i, x, y, sc = v[3] < 10 ? 10 : v[3];
    float cx = doc->w * 0.5f, cy = doc->h * 0.5f;
    for (i = 0; i < 256; i++)
        lut[i] = 0xFF000000 | (lerp_px(c0 & 0xFFFFFF, c1 & 0xFFFFFF, i) & 0xFFFFFF);
    if (v[4]) {
        /* radial: t = Abstand / Radius (halbe Diagonale * Skalierung) */
        float rad = sqrtf(cx * cx + cy * cy) * sc / 100.0f;
        LONG k = (LONG)(255.0f * 256.0f / (rad < 1.0f ? 1.0f : rad));     /* 8.8: r * k bleibt 32 bit */
        for (y = 0; y < h; y++) {
            LONG dy = oy + y - (LONG)cy, r = 0;
            ULONG *d = p + y * w;
            for (x = 0; x < w; x++) {
                LONG dx = ox + x - (LONG)cx, t;
                ULONG d2 = (ULONG)(dx * dx + dy * dy);
                while ((ULONG)((r + 1) * (r + 1)) <= d2)
                    r++;
                while (r > 0 && (ULONG)(r * r) > d2)
                    r--;
                t = (r * k) >> 8;
                d[x] = lut[t > 255 ? 255 : t];
            }
        }
        return;
    }
    {
        float a = v[2] * 3.14159265f / 180.0f, ca = cosf(a), sa = -sinf(a);  /* 0 Grad: links -> rechts */
        float half = (fabsf(ca) * doc->w + fabsf(sa) * doc->h) * 0.5f * sc / 100.0f;
        float f = 255.0f / (2.0f * (half < 1.0f ? 1.0f : half));
        LONG fx = (LONG)(ca * f * 65536.0f);
        for (y = 0; y < h; y++) {
            float t0 = ((ox - cx) * ca + (oy + y - cy) * sa) * f + 127.5f;
            LONG t = (LONG)(t0 * 65536.0f);
            ULONG *d = p + y * w;
            for (x = 0; x < w; x++, t += fx) {
                LONG q = t >> 16;
                d[x] = lut[q < 0 ? 0 : q > 255 ? 255 : q];
            }
        }
    }
}

/* --- Shadows/Highlights: weiche Helligkeit der Umgebung (Radius) bestimmt, wie
 * stark Tiefen aufgehellt bzw. Lichter abgedunkelt werden.
 * Werte: 1 Tiefen %, 2 Tiefen-Tonbreite %, 4 Lichter %, 5 Lichter-Tonbreite %, 6 Radius --- */
static LONG margin_shadowhi(const LONG *v)
{
    return v[6] * 3;
}

static void box_pass(UWORD *a, UWORD *t, LONG w, LONG h, LONG r, BOOL horiz)
{
    LONG x, y, n = horiz ? w : h, m = horiz ? h : w, st = horiz ? 1 : w, ln = horiz ? w : 1;
    LONG d = 2 * r + 1;
    for (y = 0; y < m; y++) {
        UWORD *s = a + y * ln;
        LONG sum = 0, k;
        for (k = -r; k <= r; k++)
            sum += s[(k < 0 ? 0 : k >= n ? n - 1 : k) * st];
        for (x = 0; x < n; x++) {
            LONG ia = x + r + 1, ir = x - r;
            t[x] = (UWORD)(sum / d);
            sum += s[(ia >= n ? n - 1 : ia) * st] - s[(ir < 0 ? 0 : ir) * st];
        }
        for (x = 0; x < n; x++)
            s[x * st] = t[x];
    }
}

static void run_shadowhi(ULONG *p, LONG w, LONG h, const LONG *v, LONG ox, LONG oy)
{
    UWORD *L = AllocVec(w * h * 2, MEMF_ANY), *t = AllocVec((w > h ? w : h) * 2, MEMF_ANY);
    LONG i, k, n = w * h, r = v[6] > 0 ? v[6] : 1;
    LONG ts = v[2] * 255 / 100, th = v[5] * 255 / 100;
    if (!L || !t) {
        if (L) FreeVec(L);
        if (t) FreeVec(t);
        return;
    }
    for (i = 0; i < n; i++)
        L[i] = (UWORD)LUMA((p[i] >> 16) & 0xFF, (p[i] >> 8) & 0xFF, p[i] & 0xFF);
    for (k = 0; k < 3; k++) {       /* 3 Boxpaesse ~ Gauss */
        box_pass(L, t, w, h, r, TRUE);
        box_pass(L, t, w, h, r, FALSE);
    }
    for (i = 0; i < n; i++) {
        ULONG c = p[i];
        LONG rr = (c >> 16) & 0xFF, g = (c >> 8) & 0xFF, b = c & 0xFF, lb = L[i], l = LUMA(rr, g, b), d = 0;
        if (ts > 0 && lb < ts)          /* Tiefen aufhellen */
            d += v[1] * (ts - lb) * (255 - lb) * 7 / (ts * 1000);
        if (th > 0 && lb > 255 - th)    /* Lichter abdunkeln */
            d -= v[4] * (lb - (255 - th)) * lb * 7 / (th * 1000);
        if (!d)
            continue;
        if (d > 0 && l >= 8) {          /* proportional: Farben bleiben erhalten */
            LONG f = (l + d) * 256 / l;
            rr = rr * f >> 8; g = g * f >> 8; b = b * f >> 8;
        } else if (d < 0 && l > 0) {
            LONG f = (l + d) * 256 / l;
            if (f < 0) f = 0;
            rr = rr * f >> 8; g = g * f >> 8; b = b * f >> 8;
        } else {
            rr += d; g += d; b += d;
        }
        p[i] = (c & 0xFF000000) | ((ULONG)clamp255(rr) << 16) | ((ULONG)clamp255(g) << 8) | clamp255(b);
    }
    FreeVec(L);
    FreeVec(t);
}


/* --- Selective Color: je Farbbereich (Rot, Gelb, Gruen, Cyan, Blau, Magenta,
 * Weiss, Neutral, Schwarz) Cyan/Magenta/Gelb/Schwarz in %. Werte: je Bereich
 * 5 (Titel + C M Y K) ab Index 0, Index 45 = Methode (0 relativ, 1 absolut).
 * Gewichte wie bei Photoshop: Primaerfarben max-mid, Sekundaerfarben mid-min. --- */
static void run_selcolor(ULONG *p, LONG w, LONG h, const LONG *v, LONG ox, LONG oy)
{
    LONG i, n = w * h, k, c, d[9][4];
    BOOL abs_m = v[45] != 0, any = FALSE;
    /* Aenderung der "Tinte" je Bereich und Kanal (in % * 100): ((-1 - a) * k - a) */
    for (k = 0; k < 9; k++) {
        LONG K = v[k * 5 + 4];
        for (c = 0; c < 3; c++) {
            LONG a = v[k * 5 + 1 + c];
            d[k][c] = (-100 - a) * K / 100 - a;     /* -200..200 */
            any |= d[k][c] != 0;
        }
    }
    if (!any)
        return;
    for (i = 0; i < n; i++) {
        ULONG px = p[i];
        LONG ch[3], wt[9], mx, mn, md, o[3], t;
        ch[0] = (px >> 16) & 0xFF; ch[1] = (px >> 8) & 0xFF; ch[2] = px & 0xFF;
        mx = ch[0] > ch[1] ? (ch[0] > ch[2] ? ch[0] : ch[2]) : (ch[1] > ch[2] ? ch[1] : ch[2]);
        mn = ch[0] < ch[1] ? (ch[0] < ch[2] ? ch[0] : ch[2]) : (ch[1] < ch[2] ? ch[1] : ch[2]);
        md = ch[0] + ch[1] + ch[2] - mx - mn;
        memset(wt, 0, sizeof(wt));
        /* Primaerfarben: Kanal ist das Maximum */
        if (ch[0] == mx) wt[0] = mx - md;
        else if (ch[1] == mx) wt[2] = mx - md;
        else wt[4] = mx - md;
        /* Sekundaerfarben: der fehlende Kanal ist das Minimum */
        if (ch[2] == mn) wt[1] = md - mn;          /* Gelb (R+G) */
        else if (ch[0] == mn) wt[3] = md - mn;     /* Cyan (G+B) */
        else wt[5] = md - mn;                      /* Magenta (R+B) */
        wt[6] = mn > 128 ? (mn - 128) * 2 : 0;
        t = (mx > 128 ? mx - 128 : 128 - mx) + (mn > 128 ? mn - 128 : 128 - mn);
        wt[7] = t < 255 ? 255 - t : 0;
        wt[8] = mx < 128 ? (128 - mx) * 2 : 0;
        if (wt[6] > 255) wt[6] = 255;
        if (wt[8] > 255) wt[8] = 255;
        for (c = 0; c < 3; c++) {
            LONG sum = 0, m = abs_m ? 255 : 255 - ch[c];   /* relativ: Anteil der vorhandenen Tinte */
            for (k = 0; k < 9; k++)
                if (wt[k] && d[k][c])
                    sum += d[k][c] * wt[k];                 /* % * 255 */
            /* sum / (100 * 255) = Aenderung des Kanals (0..1), mal m (0..255) */
            o[c] = clamp255(ch[c] + sum * m / (100 * 255));
        }
        p[i] = (px & 0xFF000000) | ((ULONG)o[0] << 16) | ((ULONG)o[1] << 8) | (ULONG)o[2];
    }
}

/* --- Equalize und Auto: Histogramm ueber den Bereich (mit Auswahl nur die
 * ausgewaehlten Pixel), dann Tabellen --- */
static void hist_area(const ULONG *p, LONG w, LONG h, LONG ox, LONG oy, ULONG hs[4][256])
{
    LONG x, y;
    memset(hs, 0, sizeof(ULONG) * 4 * 256);
    for (y = 0; y < h; y++)
        for (x = 0; x < w; x++) {
            ULONG c = p[y * w + x];
            LONG gx = ox + x, gy = oy + y, r, g, b;
            if (!(c >> 24))
                continue;
            if (doc->hassel && (gx >= doc->w || gy >= doc->h || doc->sel[gy * doc->w + gx] < 128))
                continue;
            r = (c >> 16) & 0xFF; g = (c >> 8) & 0xFF; b = c & 0xFF;
            hs[0][r]++; hs[1][g]++; hs[2][b]++;
            hs[3][LUMA(r, g, b)]++;
        }
}

static void run_equalize(ULONG *p, LONG w, LONG h, const LONG *v, LONG ox, LONG oy)
{
    static ULONG hs[4][256];
    ULONG tot = 0, sum = 0, first = 0;
    LONG i;
    hist_area(p, w, h, ox, oy, hs);
    for (i = 0; i < 256; i++)
        tot += hs[0][i] + hs[1][i] + hs[2][i];     /* ein gemeinsames Histogramm wie Photoshop */
    for (i = 0; i < 256 && !first; i++)
        first = hs[0][i] + hs[1][i] + hs[2][i];
    if (tot <= first) {
        for (i = 0; i < 256; i++) lut_r[i] = (UBYTE)i;
    } else
        for (i = 0; i < 256; i++) {
            sum += hs[0][i] + hs[1][i] + hs[2][i];
            lut_r[i] = clamp255((LONG)((float)(sum > first ? sum - first : 0) * 255.0f / (float)(tot - first) + 0.5f));
        }
    lut_all();
    run_lut(p, w, h, v, ox, oy);
}

/* Schwarz-/Weisspunkt eines Histogramms mit 0,1 % Beschnitt */
static void clip_points(const ULONG *hs, LONG *lo, LONG *hi)
{
    ULONG tot = 0, s = 0, lim;
    LONG i;
    for (i = 0; i < 256; i++)
        tot += hs[i];
    lim = tot / 1000;
    for (*lo = 0; *lo < 255 && (s += hs[*lo]) <= lim; (*lo)++)
        ;
    s = 0;
    for (*hi = 255; *hi > 0 && (s += hs[*hi]) <= lim; (*hi)--)
        ;
    if (*hi <= *lo) {
        *lo = 0;
        *hi = 255;
    }
}

static void stretch(UBYTE *lut, LONG lo, LONG hi)
{
    LONG i;
    for (i = 0; i < 256; i++)
        lut[i] = clamp255((i - lo) * 255 / (hi - lo));
}

/* v[0]: 0 = Auto Tone (je Kanal), 1 = Auto Contrast (gemeinsam), 2 = Auto Color */
static void run_auto(ULONG *p, LONG w, LONG h, const LONG *v, LONG ox, LONG oy)
{
    static ULONG hs[4][256];
    LONG lo, hi, k, i;
    UBYTE *lut[3];
    lut[0] = lut_r; lut[1] = lut_g; lut[2] = lut_b;
    hist_area(p, w, h, ox, oy, hs);
    if (v[0] == 1) {
        ULONG all[256];
        LONG lo2, hi2;
        for (i = 0; i < 256; i++)
            all[i] = hs[0][i] + hs[1][i] + hs[2][i];
        clip_points(all, &lo, &hi);
        (void)lo2; (void)hi2;
        stretch(lut_r, lo, hi);
        lut_all();
    } else
        for (k = 0; k < 3; k++) {
            clip_points(hs[k], &lo, &hi);
            stretch(lut[k], lo, hi);
        }
    if (v[0] == 2) {
        /* Mitten neutral: Mittelwert jedes Kanals bei mittlerer Helligkeit auf Grau ziehen */
        float mean[3] = { 0, 0, 0 }, avg;
        ULONG cnt = 0;
        LONG x, y;
        for (y = 0; y < h; y++)
            for (x = 0; x < w; x++) {
                ULONG c = p[y * w + x];
                LONG gx = ox + x, gy = oy + y, r, g, b, l;
                if (!(c >> 24) || (doc->hassel && doc->sel[gy * doc->w + gx] < 128))
                    continue;
                r = lut_r[(c >> 16) & 0xFF]; g = lut_g[(c >> 8) & 0xFF]; b = lut_b[c & 0xFF];
                l = LUMA(r, g, b);
                if (l < 48 || l > 208)
                    continue;
                mean[0] += r; mean[1] += g; mean[2] += b;
                cnt++;
            }
        if (cnt > 16) {
            avg = (mean[0] + mean[1] + mean[2]) / (3.0f * cnt);
            for (k = 0; k < 3; k++) {
                float m = mean[k] / cnt, gm;
                if (m < 1.0f || avg < 1.0f || m > 254.0f || avg > 254.0f)
                    continue;
                /* Gamma, das m auf avg abbildet; begrenzt, damit nichts kippt */
                gm = logf(avg / 255.0f) / logf(m / 255.0f);
                if (gm < 0.6f) gm = 0.6f;
                if (gm > 1.6f) gm = 1.6f;
                for (i = 0; i < 256; i++)
                    lut[k][i] = clamp255((LONG)(255.0f * powf(lut[k][i] / 255.0f, gm) + 0.5f));
            }
        }
    }
    run_lut(p, w, h, v, ox, oy);
}

/* ==== Filterpaket ab 0.8 (Distort, Render, Stylize, Other, Noise, Blur) ==== */

/* bilinear, Koordinaten 16.16, am Rand wiederholt (vormultipliziert) */
static ULONG samp(const ULONG *s, LONG w, LONG h, LONG fx, LONG fy)
{
    LONG x0 = fx >> 16, y0 = fy >> 16, ax = (fx >> 8) & 0xFF, ay = (fy >> 8) & 0xFF, x1, y1, sh;
    ULONG a, b, c, d, out = 0;
    if (x0 < 0) { x0 = 0; ax = 0; }
    if (y0 < 0) { y0 = 0; ay = 0; }
    if (x0 >= w - 1) { x0 = w - 1; ax = 0; }
    if (y0 >= h - 1) { y0 = h - 1; ay = 0; }
    x1 = x0 + (ax ? 1 : 0);
    y1 = y0 + (ay ? 1 : 0);
    a = s[y0 * w + x0]; b = s[y0 * w + x1]; c = s[y1 * w + x0]; d = s[y1 * w + x1];
    if (!ax && !ay)
        return a;
    for (sh = 0; sh < 32; sh += 8) {
        LONG pa = (a >> sh) & 0xFF, pb = (b >> sh) & 0xFF, pc = (c >> sh) & 0xFF, pd = (d >> sh) & 0xFF;
        LONG t = pa * 256 + (pb - pa) * ax, u = pc * 256 + (pd - pc) * ax;
        out |= (ULONG)((t * 256 + (u - t) * ay + 32768) >> 16) << sh;
    }
    return out;
}

/* Verzerrung: f liefert fuer jeden Zielpunkt die Quelle (Gleitkomma, Pixel) */
typedef void (*MapFn)(float x, float y, float cx, float cy, float rx, float ry, const LONG *v, float *sx, float *sy);

static void distort(ULONG *p, LONG w, LONG h, const LONG *v, MapFn fn)
{
    ULONG *src = AllocVec(w * h * 4, MEMF_ANY);
    float cx = w * 0.5f, cy = h * 0.5f, rx = w * 0.5f, ry = h * 0.5f;
    LONG x, y;
    if (!src)
        return;
    CopyMem(p, src, w * h * 4);
    for (y = 0; y < h; y++)
        for (x = 0; x < w; x++) {
            float sx, sy;
            fn(x + 0.5f, y + 0.5f, cx, cy, rx, ry, v, &sx, &sy);
            p[y * w + x] = samp(src, w, h, (LONG)((sx - 0.5f) * 65536.0f), (LONG)((sy - 0.5f) * 65536.0f));
        }
    FreeVec(src);
}

/* Twirl: Drehung nimmt von der Mitte zum Rand linear ab */
static void map_twirl(float x, float y, float cx, float cy, float rx, float ry, const LONG *v, float *sx, float *sy)
{
    float dx = x - cx, dy = y - cy, r = rx < ry ? rx : ry, d = sqrtf(dx * dx + dy * dy);
    *sx = x;
    *sy = y;
    if (d < r) {
        float a = v[0] * (3.14159265f / 180.0f) * (1.0f - d / r), c = cosf(a), s = sinf(a);
        *sx = cx + dx * c - dy * s;
        *sy = cy + dx * s + dy * c;
    }
}

static void run_twirl(ULONG *p, LONG w, LONG h, const LONG *v, LONG ox, LONG oy)
{
    distort(p, w, h, v, map_twirl);
}

/* Pinch (wie GIMP Whirl and Pinch): positiv zieht zur Mitte */
static void map_pinch(float x, float y, float cx, float cy, float rx, float ry, const LONG *v, float *sx, float *sy)
{
    float dx = (x - cx) / rx, dy = (y - cy) / ry, d = dx * dx + dy * dy;
    *sx = x;
    *sy = y;
    if (d < 1.0f && d > 0.0f) {
        float f = powf(sinf(1.5707963f * sqrtf(d)), -v[0] / 100.0f);
        *sx = cx + dx * f * rx;
        *sy = cy + dy * f * ry;
    }
}

static void run_pinch(ULONG *p, LONG w, LONG h, const LONG *v, LONG ox, LONG oy)
{
    distort(p, w, h, v, map_pinch);
}

/* Spherize: positiv woelbt nach aussen (Kugel), negativ nach innen */
static void map_spherize(float x, float y, float cx, float cy, float rx, float ry, const LONG *v, float *sx, float *sy)
{
    float dx = (x - cx) / rx, dy = (y - cy) / ry, d = sqrtf(dx * dx + dy * dy), a = v[0] / 100.0f, rs;
    *sx = x;
    *sy = y;
    if (d < 1.0f && d > 0.0f) {
        if (a >= 0)
            rs = d + (asinf(d) * 0.63661977f - d) * a;
        else
            rs = d + (sinf(d * 1.5707963f) - d) * -a;
        *sx = cx + dx / d * rs * rx;
        *sy = cy + dy / d * rs * ry;
    }
}

static void run_spherize(ULONG *p, LONG w, LONG h, const LONG *v, LONG ox, LONG oy)
{
    distort(p, w, h, v, map_spherize);
}

/* Wave: v0 Wellenlaenge (px), v1 Amplitude (px), v2 Form (Sinus/Dreieck/Rechteck) */
static float wave_f(float t, LONG kind)
{
    t -= floorf(t);
    if (kind == 1)
        return t < 0.5f ? 4.0f * t - 1.0f : 3.0f - 4.0f * t;
    if (kind == 2)
        return t < 0.5f ? 1.0f : -1.0f;
    return sinf(t * 6.2831853f);
}

static void map_wave(float x, float y, float cx, float cy, float rx, float ry, const LONG *v, float *sx, float *sy)
{
    float wl = v[0] > 0 ? (float)v[0] : 1.0f;
    *sx = x + v[1] * wave_f(y / wl, v[2]);
    *sy = y + v[1] * wave_f(x / wl, v[2]);
}

static void run_wave(ULONG *p, LONG w, LONG h, const LONG *v, LONG ox, LONG oy)
{
    distort(p, w, h, v, map_wave);
}

/* Ripple: wie Photoshop Betrag (%) und Groesse klein/mittel/gross */
static void map_ripple(float x, float y, float cx, float cy, float rx, float ry, const LONG *v, float *sx, float *sy)
{
    static const float wl[3] = { 8.0f, 18.0f, 40.0f };
    float a = v[0] / 100.0f * (v[1] == 0 ? 2.0f : v[1] == 1 ? 4.0f : 7.0f), l = wl[v[1] < 0 || v[1] > 2 ? 1 : v[1]];
    *sx = x + a * sinf(y / l * 6.2831853f);
    *sy = y + a * sinf(x / l * 6.2831853f);
}

static void run_ripple(ULONG *p, LONG w, LONG h, const LONG *v, LONG ox, LONG oy)
{
    distort(p, w, h, v, map_ripple);
}

/* Polar Coordinates: v0 = 0 Rechteckig nach polar, 1 polar nach rechteckig */
static void map_polar(float x, float y, float cx, float cy, float rx, float ry, const LONG *v, float *sx, float *sy)
{
    float w = rx * 2.0f, h = ry * 2.0f;
    if (v[0] == 0) {
        /* Ziel ist polar: Winkel (oben, im Uhrzeigersinn) -> x, Abstand -> y */
        float dx = (x - cx) / rx, dy = (y - cy) / ry, t = atan2f(dx, -dy);
        if (t < 0)
            t += 6.2831853f;
        *sx = t / 6.2831853f * w;
        *sy = sqrtf(dx * dx + dy * dy) * h;
    } else {
        float t = x / w * 6.2831853f, r = y / h;
        *sx = cx + r * sinf(t) * rx;
        *sy = cy - r * cosf(t) * ry;
    }
}

static void run_polar(ULONG *p, LONG w, LONG h, const LONG *v, LONG ox, LONG oy)
{
    distort(p, w, h, v, map_polar);
}

/* ---- Wolken: Wertrauschen in Oktaven, Vorder- -> Hintergrundfarbe,
 * an Dokumentkoordinaten ausgerichtet (Vorschau und Auswahl nahtlos) ---- */
static ULONG cl_seed = 1;

static LONG lattice(LONG x, LONG y, LONG o)
{
    ULONG hsh = (ULONG)x * 374761393u + (ULONG)y * 668265263u + (ULONG)o * 2246822519u + cl_seed * 3266489917u;
    hsh = (hsh ^ (hsh >> 13)) * 1274126177u;
    return (LONG)((hsh ^ (hsh >> 16)) & 0xFF);
}

static LONG cloud_val(LONG gx, LONG gy, LONG base)
{
    LONG o, sum = 0, amp = 128, tot = 0, cell = base;
    for (o = 0; o < 7 && cell >= 1; o++, cell >>= 1, amp >>= 1) {
        LONG cx = gx / cell, cy = gy / cell, fx = (gx % cell) * 256 / cell, fy = (gy % cell) * 256 / cell;
        LONG a = lattice(cx, cy, o), b = lattice(cx + 1, cy, o), c = lattice(cx, cy + 1, o), d = lattice(cx + 1, cy + 1, o);
        LONG t, u;
        fx = fx * fx * (768 - 2 * fx) >> 16;        /* smoothstep */
        fy = fy * fy * (768 - 2 * fy) >> 16;
        t = a * 256 + (b - a) * fx;
        u = c * 256 + (d - c) * fx;
        sum += ((t * 256 + (u - t) * fy) >> 16) * amp;
        tot += amp;
    }
    return tot ? clamp255(sum / tot) : 128;
}

static void run_clouds(ULONG *p, LONG w, LONG h, const LONG *v, LONG ox, LONG oy)
{
    LONG x, y, base = (doc->w > doc->h ? doc->w : doc->h) / 3;
    ULONG c0 = fg_color & 0xFFFFFF, c1 = bg_color & 0xFFFFFF;
    LONG r0 = (c0 >> 16) & 0xFF, g0 = (c0 >> 8) & 0xFF, b0 = c0 & 0xFF;
    LONG dr = (LONG)((c1 >> 16) & 0xFF) - r0, dg = (LONG)((c1 >> 8) & 0xFF) - g0, db = (LONG)(c1 & 0xFF) - b0;
    if (base < 8)
        base = 8;
    for (y = 0; y < h; y++)
        for (x = 0; x < w; x++) {
            LONG t = cloud_val(ox + x, oy + y, base);
            ULONG c = ((ULONG)(r0 + dr * t / 255) << 16) | ((ULONG)(g0 + dg * t / 255) << 8) | (ULONG)(b0 + db * t / 255);
            if (v[0]) {     /* Difference Clouds: mit dem Bild verrechnen, Alpha bleibt */
                ULONG q = p[y * w + x];
                LONG k, out = 0;
                for (k = 0; k < 24; k += 8) {
                    LONG a = (q >> k) & 0xFF, b = (c >> k) & 0xFF;
                    out |= (a > b ? a - b : b - a) << k;
                }
                p[y * w + x] = (q & 0xFF000000) | (ULONG)out;
            } else
                p[y * w + x] = 0xFF000000 | c;
        }
}

/* ---- Oil Paint: haeufigste Helligkeitsstufe der Umgebung, deren Mittelfarbe ---- */
static LONG margin_oil(const LONG *v) { return v[0] + 1; }

static void run_oil(ULONG *p, LONG w, LONG h, const LONG *v, LONG ox, LONG oy)
{
    LONG r = v[0], lv = v[1] < 2 ? 2 : v[1] > 64 ? 64 : v[1], x, y, i, j;
    ULONG *src = AllocVec(w * h * 4, MEMF_ANY);
    UBYTE *bin = AllocVec(w * h, MEMF_ANY);
    if (!src || !bin)
        goto out;
    CopyMem(p, src, w * h * 4);
    for (i = 0; i < w * h; i++)
        bin[i] = (UBYTE)(luma(src[i]) * lv / 256);
    for (y = 0; y < h; y++)
        for (x = 0; x < w; x++) {
            ULONG cnt[64], sa[64], sr[64], sg[64], sb[64];
            LONG best = 0;
            memset(cnt, 0, lv * 4);
            memset(sa, 0, lv * 4); memset(sr, 0, lv * 4); memset(sg, 0, lv * 4); memset(sb, 0, lv * 4);
            for (j = -r; j <= r; j++) {
                LONG yy = y + j;
                if (yy < 0 || yy >= h)
                    continue;
                for (i = -r; i <= r; i++) {
                    LONG xx = x + i, k;
                    ULONG q;
                    if (xx < 0 || xx >= w)
                        continue;
                    k = bin[yy * w + xx];
                    q = src[yy * w + xx];
                    cnt[k]++;
                    sa[k] += q >> 24; sr[k] += (q >> 16) & 0xFF; sg[k] += (q >> 8) & 0xFF; sb[k] += q & 0xFF;
                }
            }
            for (i = 1; i < lv; i++)
                if (cnt[i] > cnt[best])
                    best = i;
            if (cnt[best])
                p[y * w + x] = ((sa[best] / cnt[best]) << 24) | ((sr[best] / cnt[best]) << 16) |
                               ((sg[best] / cnt[best]) << 8) | (sb[best] / cnt[best]);
        }
out:
    if (src) FreeVec(src);
    if (bin) FreeVec(bin);
}

/* ---- Wind: helle Pixel ziehen Schlieren gegen die Windrichtung.
 * v0 Staerke (Laenge), v1 0 = von rechts, 1 = von links ---- */
static LONG margin_wind(const LONG *v) { return v[0] * 2 + 2; }

static void run_wind(ULONG *p, LONG w, LONG h, const LONG *v, LONG ox, LONG oy)
{
    LONG x, y, len = v[0] < 1 ? 1 : v[0], dir = v[1] ? 1 : -1;
    for (y = 0; y < h; y++) {
        LONG acc[3] = { 0, 0, 0 }, k, x0 = dir > 0 ? 0 : w - 1, decay;
        rng = 0x9E3779B9u ^ (ULONG)(oy + y) * 2654435761u;
        /* je Zeile etwas andere Laenge: ungleichmaessige Schlieren */
        decay = 256 - 256 / (len / 2 + 1 + (LONG)(xorshift() % (ULONG)(len + 1)));
        for (x = x0; x >= 0 && x < w; x += dir) {
            ULONG q = p[y * w + x], out = q & 0xFF000000;
            for (k = 0; k < 3; k++) {
                LONG c = (q >> (k * 8)) & 0xFF;
                acc[k] = acc[k] * decay >> 8;
                if (c > acc[k])
                    acc[k] = c;
                out |= (ULONG)acc[k] << (k * 8);
            }
            p[y * w + x] = out;
        }
    }
}

/* ---- Solarize: Werte ueber der Mitte werden umgekehrt ---- */
static void run_solarize(ULONG *p, LONG w, LONG h, const LONG *v, LONG ox, LONG oy)
{
    LONG i, n = w * h, k;
    for (i = 0; i < n; i++) {
        ULONG q = p[i], out = q & 0xFF000000;
        for (k = 0; k < 24; k += 8) {
            LONG c = (q >> k) & 0xFF;
            out |= (ULONG)(c > 127 ? 255 - c : c) << k;
        }
        p[i] = out;
    }
}

/* ---- Diffuse: jedes Pixel nimmt ein zufaelliges aus der Naehe (Dokumentkoordinaten) ---- */
static LONG margin_diffuse(const LONG *v) { return 3; }

static void run_diffuse(ULONG *p, LONG w, LONG h, const LONG *v, LONG ox, LONG oy)
{
    ULONG *src = AllocVec(w * h * 4, MEMF_ANY);
    LONG x, y;
    if (!src)
        return;
    CopyMem(p, src, w * h * 4);
    for (y = 0; y < h; y++)
        for (x = 0; x < w; x++) {
            ULONG hsh = (ULONG)(ox + x) * 374761393u + (ULONG)(oy + y) * 668265263u;
            LONG sx, sy;
            hsh = (hsh ^ (hsh >> 13)) * 1274126177u;
            hsh ^= hsh >> 16;
            sx = x + (LONG)(hsh % 5) - 2;
            sy = y + (LONG)((hsh >> 8) % 5) - 2;
            if (sx < 0) sx = 0;
            if (sx >= w) sx = w - 1;
            if (sy < 0) sy = 0;
            if (sy >= h) sy = h - 1;
            p[y * w + x] = src[sy * w + sx];
        }
    FreeVec(src);
}

/* ---- Minimum / Maximum je Kanal (Quadrat, getrennt waagrecht/senkrecht) ---- */
static LONG margin_minmax(const LONG *v) { return v[0] + 1; }

static void minmax(ULONG *p, LONG w, LONG h, LONG r, BOOL mx)
{
    ULONG *t = AllocVec(w * h * 4, MEMF_ANY);
    LONG x, y, k, pass;
    if (!t)
        return;
    for (pass = 0; pass < 2; pass++) {
        const ULONG *s = pass ? t : p;
        ULONG *d = pass ? p : t;
        for (y = 0; y < h; y++)
            for (x = 0; x < w; x++) {
                ULONG best = s[y * w + x];
                for (k = -r; k <= r; k++) {
                    LONG xx = pass ? x : x + k, yy = pass ? y + k : y, sh;
                    ULONG q, out = 0;
                    if (xx < 0 || yy < 0 || xx >= w || yy >= h)
                        continue;
                    q = s[yy * w + xx];
                    for (sh = 0; sh < 32; sh += 8) {
                        ULONG a = (best >> sh) & 0xFF, b = (q >> sh) & 0xFF;
                        out |= (mx ? (a > b ? a : b) : (a < b ? a : b)) << sh;
                    }
                    best = out;
                }
                d[y * w + x] = best;
            }
    }
    FreeVec(t);
}

static void run_minimum(ULONG *p, LONG w, LONG h, const LONG *v, LONG ox, LONG oy)
{
    minmax(p, w, h, v[0], FALSE);
}

static void run_maximum(ULONG *p, LONG w, LONG h, const LONG *v, LONG ox, LONG oy)
{
    minmax(p, w, h, v[0], TRUE);
}

/* ---- Offset: verschieben, v2 = 0 herumwickeln, 1 Rand wiederholen, 2 transparent ---- */
static void run_offset(ULONG *p, LONG w, LONG h, const LONG *v, LONG ox, LONG oy)
{
    ULONG *src = AllocVec(w * h * 4, MEMF_ANY);
    LONG x, y;
    if (!src)
        return;
    CopyMem(p, src, w * h * 4);
    for (y = 0; y < h; y++)
        for (x = 0; x < w; x++) {
            LONG sx = x - v[0], sy = y - v[1];
            ULONG q;
            if (v[2] == 0) {
                sx %= w; if (sx < 0) sx += w;
                sy %= h; if (sy < 0) sy += h;
                q = src[sy * w + sx];
            } else if (v[2] == 1) {
                sx = sx < 0 ? 0 : sx >= w ? w - 1 : sx;
                sy = sy < 0 ? 0 : sy >= h ? h - 1 : sy;
                q = src[sy * w + sx];
            } else
                q = sx < 0 || sy < 0 || sx >= w || sy >= h ? 0 : src[sy * w + sx];
            p[y * w + x] = q;
        }
    FreeVec(src);
}

/* ---- Despeckle: 3x3-Median nur in ruhigen Flaechen (Kanten bleiben) ---- */
static LONG margin_desp(const LONG *v) { return 2; }

/* Median der 3x3-Umgebung je Kanal: 9 Werte einfuegend sortieren */
static ULONG median9(const ULONG *s, LONG w, LONG h, LONG x, LONG y)
{
    ULONG out = 0, q[9];
    LONG sh, i, j, n = 0;
    for (j = -1; j <= 1; j++)
        for (i = -1; i <= 1; i++) {
            LONG xx = x + i < 0 ? 0 : x + i >= w ? w - 1 : x + i, yy = y + j < 0 ? 0 : y + j >= h ? h - 1 : y + j;
            q[n++] = s[yy * w + xx];
        }
    for (sh = 0; sh < 32; sh += 8) {
        UBYTE v[9];
        for (i = 0; i < 9; i++) {
            UBYTE c = (UBYTE)(q[i] >> sh);
            for (j = i; j > 0 && v[j - 1] > c; j--)
                v[j] = v[j - 1];
            v[j] = c;
        }
        out |= (ULONG)v[4] << sh;
    }
    return out;
}

static void run_despeckle(ULONG *p, LONG w, LONG h, const LONG *v, LONG ox, LONG oy)
{
    ULONG *src = AllocVec(w * h * 4, MEMF_ANY);
    UBYTE *l = AllocVec(w * h, MEMF_ANY);
    LONG x, y, i, j;
    if (!src || !l)
        goto out;
    CopyMem(p, src, w * h * 4);
    for (i = 0; i < w * h; i++)
        l[i] = (UBYTE)luma(src[i]);
    for (y = 0; y < h; y++)
        for (x = 0; x < w; x++) {
            LONG lo = 255, hi = 0;
            for (j = -1; j <= 1; j++) {
                const UBYTE *r = l + (y + j < 0 ? 0 : y + j >= h ? h - 1 : y + j) * w;
                for (i = -1; i <= 1; i++) {
                    LONG c = r[x + i < 0 ? 0 : x + i >= w ? w - 1 : x + i];
                    if (c < lo) lo = c;
                    if (c > hi) hi = c;
                }
            }
            if (hi - lo < 48)       /* keine Kante */
                p[y * w + x] = median9(src, w, h, x, y);
        }
out:
    if (src) FreeVec(src);
    if (l) FreeVec(l);
}

/* ---- Dust & Scratches: Median, aber nur wo das Pixel um mehr als die
 * Schwelle davon abweicht ---- */
static LONG margin_dust(const LONG *v) { return v[0] + 1; }

static void run_dust(ULONG *p, LONG w, LONG h, const LONG *v, LONG ox, LONG oy)
{
    ULONG *src = AllocVec(w * h * 4, MEMF_ANY);
    LONG i, t = v[1];
    if (!src)
        return;
    CopyMem(p, src, w * h * 4);
    run_median(p, w, h, v, ox, oy);         /* v[0] = Radius */
    for (i = 0; i < w * h; i++) {
        ULONG a = src[i], m = p[i];
        LONG d = luma(a) - luma(m);
        if (d < 0)
            d = -d;
        if (d <= t)
            p[i] = a;
    }
    FreeVec(src);
}

/* ---- Average: Mittelwert der Auswahl (bzw. des Bilds) ---- */
static void run_average(ULONG *p, LONG w, LONG h, const LONG *v, LONG ox, LONG oy)
{
    float sa = 0, sr = 0, sg = 0, sb = 0, n = 0;
    LONG x, y;
    ULONG avg;
    for (y = 0; y < h; y++)
        for (x = 0; x < w; x++) {
            ULONG q = p[y * w + x];
            LONG gx = ox + x, gy = oy + y, s = 255;
            if (doc->hassel && (gx >= doc->w || gy >= doc->h || !(s = doc->sel[gy * doc->w + gx])))
                continue;
            sa += (float)(q >> 24) * s; sr += (float)((q >> 16) & 0xFF) * s;
            sg += (float)((q >> 8) & 0xFF) * s; sb += (float)(q & 0xFF) * s;
            n += s;
        }
    if (n <= 0)
        return;
    avg = ((ULONG)(sa / n + 0.5f) << 24) | ((ULONG)(sr / n + 0.5f) << 16) | ((ULONG)(sg / n + 0.5f) << 8) |
          (ULONG)(sb / n + 0.5f);
    for (x = 0; x < w * h; x++)
        p[x] = avg;
}

/* ---- Blur / Blur More: 3x3 Binomial, einmal bzw. dreimal ---- */
static LONG margin_blur3(const LONG *v) { return v[0] + 1; }

static void run_blur3(ULONG *p, LONG w, LONG h, const LONG *v, LONG ox, LONG oy)
{
    ULONG *src = AllocVec(w * h * 4, MEMF_ANY);
    LONG x, y, it;
    if (!src)
        return;
    for (it = 0; it < v[0]; it++) {
        CopyMem(p, src, w * h * 4);
        for (y = 0; y < h; y++) {
            const ULONG *u = src + (y > 0 ? y - 1 : 0) * w, *m = src + y * w, *d = src + (y < h - 1 ? y + 1 : y) * w;
            for (x = 0; x < w; x++) {
                LONG xl = x > 0 ? x - 1 : 0, xr = x < w - 1 ? x + 1 : x, sh;
                ULONG out = 0;
                for (sh = 0; sh < 32; sh += 8) {
#define C(r, i) (((r)[i] >> sh) & 0xFF)
                    ULONG s = C(u, xl) + 2 * C(u, x) + C(u, xr) + 2 * C(m, xl) + 4 * C(m, x) + 2 * C(m, xr) +
                              C(d, xl) + 2 * C(d, x) + C(d, xr);
#undef C
                    out |= ((s + 8) >> 4) << sh;
                }
                p[y * w + x] = out;
            }
        }
    }
    FreeVec(src);
}

/* ---- Radial Blur: v0 Betrag, v1 0 = Kreisen (Spin), 1 = Strahlen (Zoom); Mitte der Auswahl ---- */
static void run_radial(ULONG *p, LONG w, LONG h, const LONG *v, LONG ox, LONG oy)
{
    ULONG *src = AllocVec(w * h * 4, MEMF_ANY);
    LONG x, y, k, ns = 24, cs[24], sn[24], sc[24];
    float cx = w * 0.5f, cy = h * 0.5f;
    if (!src)
        return;
    CopyMem(p, src, w * h * 4);
    for (k = 0; k < ns; k++) {
        float t = (k - (ns - 1) * 0.5f) / (ns - 1);     /* -0.5..0.5 */
        float a = t * v[0] * (3.14159265f / 180.0f);    /* Spin: Betrag in Grad gesamt */
        cs[k] = (LONG)(cosf(a) * 16384.0f);
        sn[k] = (LONG)(sinf(a) * 16384.0f);
        sc[k] = (LONG)((1.0f - (t + 0.5f) * v[0] / 200.0f) * 16384.0f);    /* Zoom zur Mitte */
    }
    for (y = 0; y < h; y++)
        for (x = 0; x < w; x++) {
            LONG dx = (LONG)((x + 0.5f - cx) * 4.0f), dy = (LONG)((y + 0.5f - cy) * 4.0f);   /* 1/4 px */
            ULONG sa = 0, sr = 0, sg = 0, sb = 0;
            for (k = 0; k < ns; k++) {
                LONG sx, sy;
                ULONG q;
                if (v[1]) {
                    sx = (LONG)(cx * 4.0f) + (dx * sc[k] >> 14);
                    sy = (LONG)(cy * 4.0f) + (dy * sc[k] >> 14);
                } else {
                    sx = (LONG)(cx * 4.0f) + ((dx * cs[k] - dy * sn[k]) >> 14);
                    sy = (LONG)(cy * 4.0f) + ((dx * sn[k] + dy * cs[k]) >> 14);
                }
                sx >>= 2;
                sy >>= 2;
                if (sx < 0) sx = 0;
                if (sx >= w) sx = w - 1;
                if (sy < 0) sy = 0;
                if (sy >= h) sy = h - 1;
                q = src[sy * w + sx];
                sa += q >> 24; sr += (q >> 16) & 0xFF; sg += (q >> 8) & 0xFF; sb += q & 0xFF;
            }
            p[y * w + x] = ((sa / ns) << 24) | ((sr / ns) << 16) | ((sg / ns) << 8) | (sb / ns);
        }
    FreeVec(src);
}

/* ---- Crystallize: Zellen um zufaellig versetzte Gitterpunkte (Dokumentkoordinaten),
 * jede Zelle in der Farbe ihres Mittelpunkts ---- */
static LONG margin_crystal(const LONG *v) { return v[0] * 2 + 2; }

static void run_crystal(ULONG *p, LONG w, LONG h, const LONG *v, LONG ox, LONG oy)
{
    ULONG *src = AllocVec(w * h * 4, MEMF_ANY);
    LONG c = v[0] < 3 ? 3 : v[0], x, y;
    if (!src)
        return;
    CopyMem(p, src, w * h * 4);
    for (y = 0; y < h; y++)
        for (x = 0; x < w; x++) {
            LONG gx = ox + x, gy = oy + y, cx = gx / c, cy = gy / c, i, j, best = 0x7FFFFFFF, bx = gx, by = gy;
            for (j = -1; j <= 1; j++)
                for (i = -1; i <= 1; i++) {
                    LONG qx = cx + i, qy = cy + j, sx, sy, d;
                    ULONG hsh = (ULONG)qx * 374761393u + (ULONG)qy * 668265263u;
                    hsh = (hsh ^ (hsh >> 13)) * 1274126177u;
                    hsh ^= hsh >> 16;
                    sx = qx * c + (LONG)(hsh % (ULONG)c);
                    sy = qy * c + (LONG)((hsh >> 12) % (ULONG)c);
                    d = (sx - gx) * (sx - gx) + (sy - gy) * (sy - gy);
                    if (d < best) {
                        best = d;
                        bx = sx;
                        by = sy;
                    }
                }
            bx -= ox;
            by -= oy;
            if (bx < 0) bx = 0;
            if (bx >= w) bx = w - 1;
            if (by < 0) by = 0;
            if (by >= h) by = h - 1;
            p[y * w + x] = src[by * w + bx];
        }
    FreeVec(src);
}

static Filter filters[] = {
    { CMD_ADJ_BRICON, "Brightness/Contrast", 2,
      { { "Brightness:", 0, -150, 150, "", 1 }, { "Contrast:", 0, -50, 100, "", 1 } },
      { 0, 0 }, FALSE, NULL, run_bricon, NULL },
    { CMD_ADJ_LEVELS, "Levels", 5,
      { { "Input Black:", 0, 0, 253, "", 1 }, { "Gamma:", 0, 10, 999, "", 100 },
        { "Input White:", 0, 2, 255, "", 1 }, { "Output Black:", 0, 0, 255, "", 1 },
        { "Output White:", 0, 0, 255, "", 1 } },
      { 0, 100, 255, 0, 255 }, FALSE, NULL, run_levels, levels_custom },
    { CMD_ADJ_CURVES, "Curves", 0, { { 0 } }, { 0 }, FALSE, NULL, run_curves, curves_custom },
    { CMD_ADJ_HUESAT, "Hue/Saturation", 3,
      { { "Hue:", 0, -180, 180, "°", 1 }, { "Saturation:", 0, -100, 100, "", 1 },
        { "Lightness:", 0, -100, 100, "", 1 } },
      { 0, 0, 0 }, FALSE, NULL, run_huesat, NULL },
    { CMD_ADJ_DESAT, "Desaturate", 0, { { 0 } }, { 0 }, FALSE, NULL, run_desat, NULL },
    { CMD_ADJ_INVERT, "Invert", 0, { { 0 } }, { 0 }, FALSE, NULL, run_invert, NULL },
    { CMD_ADJ_THRESH, "Threshold", 1,
      { { "Threshold Level:", 0, 1, 255, "", 1 } }, { 128 }, FALSE, NULL, run_thresh, NULL },
    { CMD_ADJ_POSTER, "Posterize", 1,
      { { "Levels:", 0, 2, 255, "", 1 } }, { 4 }, FALSE, NULL, run_poster, NULL },
    { CMD_FLT_GAUSS, "Gaussian Blur", 1,
      { { "Radius:", 0, 1, 1000, "px", 10 } }, { 20 }, TRUE, margin_gauss, run_gauss, NULL },
    { CMD_FLT_UNSHARP, "Unsharp Mask", 3,
      { { "Amount:", 0, 1, 500, "%", 1 }, { "Radius:", 0, 1, 1000, "px", 10 },
        { "Threshold:", 0, 0, 255, "", 1 } },
      { 100, 10, 0 }, TRUE, margin_unsharp, run_unsharp, NULL },
    { CMD_FLT_NOISE, "Add Noise", 1,
      { { "Amount:", 0, 1, 100, "%", 1 } }, { 12 }, FALSE, NULL, run_noise, NULL },
    { CMD_FLT_EMBOSS, "Emboss", 3,
      { { "Angle:", 0, -180, 180, "°", 1 }, { "Height:", 0, 1, 10, "px", 1 },
        { "Amount:", 0, 1, 500, "%", 1 } },
      { 135, 3, 100 }, FALSE, margin_emboss, run_emboss, NULL },
    { CMD_FLT_MOSAIC, "Mosaic", 1,
      { { "Cell Size:", 0, 2, 200, "px", 1 } }, { 10 }, TRUE, margin_mosaic, run_mosaic, NULL },
    { CMD_FLT_MOTION, "Motion Blur", 2,
      { { "Angle:", 0, -90, 90, "°", 1 }, { "Distance:", 0, 1, 200, "px", 1 } },
      { 0, 10 }, TRUE, margin_motion, run_motion, NULL },
    { CMD_FLT_BOX, "Box Blur", 1,
      { { "Radius:", 0, 1, 200, "px", 1 } }, { 5 }, TRUE, margin_box, run_box, NULL },
    { CMD_FLT_MEDIAN, "Median", 1,
      { { "Radius:", 0, 1, 20, "px", 1 } }, { 1 }, TRUE, margin_median, run_median, NULL },
    { CMD_FLT_SHARPEN, "Sharpen", 0, { { 0 } }, { 4 }, TRUE, margin_one, run_sharpen, NULL },
    { CMD_FLT_SHARPEN_MORE, "Sharpen More", 0, { { 0 } }, { 12 }, TRUE, margin_one, run_sharpen, NULL },
    { CMD_FLT_HIGHPASS, "High Pass", 1,
      { { "Radius:", 0, 1, 2500, "px", 10 } }, { 100 }, FALSE, margin_highpass, run_highpass, NULL },
    { CMD_FLT_EDGES, "Find Edges", 0, { { 0 } }, { 0 }, FALSE, margin_one, run_edges, NULL },
    { CMD_FLT_QUANT, "Reduce Colors", 0, { { 0 } }, { QP_ADAPTIVE, QM_NORMAL, 32, QD_FS, 100, 1 },
      FALSE, NULL, run_quant, quant_dialog },
    /* ab 0.8 */
#define SLB(t) { t, 0, DLG_LABEL, DLG_LABEL, "", 1 }
#define SCK(t) { t, 0, DLG_CHECK, DLG_CHECK, "", 1 }
#define SCO(t) { t, 0, DLG_COLOR, DLG_COLOR, "", 1 }
    { CMD_ADJ_EXPOSURE, "Exposure", 3,
      { { "Exposure:", 0, -2000, 2000, "", 100 }, { "Offset:", 0, -50, 50, "", 100 },
        { "Gamma Correction:", 0, 1, 999, "", 100 } },
      { 0, 0, 100 }, FALSE, NULL, run_exposure, NULL },
    { CMD_ADJ_VIBRANCE, "Vibrance", 2,
      { { "Vibrance:", 0, -100, 100, "", 1 }, { "Saturation:", 0, -100, 100, "", 1 } },
      { 0, 0 }, FALSE, NULL, run_vibrance, NULL },
    { CMD_ADJ_COLORBAL, "Color Balance", 13,
      { SLB("Shadows"), { "Cyan - Red:", 0, -100, 100, "", 1 }, { "Magenta - Green:", 0, -100, 100, "", 1 },
        { "Yellow - Blue:", 0, -100, 100, "", 1 },
        SLB("Midtones"), { "Cyan - Red:", 0, -100, 100, "", 1 }, { "Magenta - Green:", 0, -100, 100, "", 1 },
        { "Yellow - Blue:", 0, -100, 100, "", 1 },
        SLB("Highlights"), { "Cyan - Red:", 0, -100, 100, "", 1 }, { "Magenta - Green:", 0, -100, 100, "", 1 },
        { "Yellow - Blue:", 0, -100, 100, "", 1 }, SCK("Preserve Luminosity") },
      { 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1 }, FALSE, NULL, run_colorbal, NULL },
    { CMD_ADJ_BW, "Black & White", 9,
      { { "Reds:", 0, -200, 300, "%", 1 }, { "Yellows:", 0, -200, 300, "%", 1 },
        { "Greens:", 0, -200, 300, "%", 1 }, { "Cyans:", 0, -200, 300, "%", 1 },
        { "Blues:", 0, -200, 300, "%", 1 }, { "Magentas:", 0, -200, 300, "%", 1 },
        SCK("Tint"), { "Hue:", 0, 0, 359, "°", 1 }, { "Saturation:", 0, 0, 100, "%", 1 } },
      { 40, 60, 40, 60, 20, 80, 0, 42, 20 }, FALSE, NULL, run_bw, NULL },
    { CMD_ADJ_PHOTOFLT, "Photo Filter", 3,
      { SCO("Color:"), { "Density:", 0, 1, 100, "%", 1 }, SCK("Preserve Luminosity") },
      { 0xEC8A00, 25, 1 }, FALSE, NULL, run_photoflt, NULL },
    { CMD_ADJ_CHMIX, "Channel Mixer", 16,
      { SLB("Red Output"), { "Red:", 0, -200, 200, "%", 1 }, { "Green:", 0, -200, 200, "%", 1 },
        { "Blue:", 0, -200, 200, "%", 1 }, { "Constant:", 0, -200, 200, "%", 1 },
        SLB("Green Output"), { "Red:", 0, -200, 200, "%", 1 }, { "Green:", 0, -200, 200, "%", 1 },
        { "Blue:", 0, -200, 200, "%", 1 }, { "Constant:", 0, -200, 200, "%", 1 },
        SLB("Blue Output"), { "Red:", 0, -200, 200, "%", 1 }, { "Green:", 0, -200, 200, "%", 1 },
        { "Blue:", 0, -200, 200, "%", 1 }, { "Constant:", 0, -200, 200, "%", 1 },
        SCK("Monochrome (uses Red Output)") },
      { 0, 100, 0, 0, 0, 0, 0, 100, 0, 0, 0, 0, 0, 100, 0, 0 }, FALSE, NULL, run_chmix, NULL },
    { CMD_FILL_SOLID, "Solid Color", 1, { SCO("Color:") }, { 0x000000 }, FALSE, NULL, run_fillsolid, NULL },
    { CMD_FILL_GRAD, "Gradient Fill", 6,
      { SCO("Color 1:"), SCO("Color 2:"), { "Angle:", 0, -180, 180, "\xc2\xb0", 1 },
        { "Scale:", 0, 10, 150, "%", 1 }, SCK("Radial"), SCK("Reverse") },
      { 0x000000, 0xFFFFFF, 0, 100, 0, 0 }, FALSE, NULL, run_fillgrad, NULL },
    { CMD_ADJ_GRADMAP, "Gradient Map", 3,
      { SCO("Shadows:"), SCO("Highlights:"), SCK("Reverse") },
      { 0x000000, 0xFFFFFF, 0 }, FALSE, NULL, run_gradmap, NULL },
    { CMD_ADJ_SELCOLOR, "Selective Color", 46,
      { SLB("Reds"),
        { "Cyan:", 0, -100, 100, "%", 1 },
        { "Magenta:", 0, -100, 100, "%", 1 },
        { "Yellow:", 0, -100, 100, "%", 1 },
        { "Black:", 0, -100, 100, "%", 1 },
        SLB("Yellows"),
        { "Cyan:", 0, -100, 100, "%", 1 },
        { "Magenta:", 0, -100, 100, "%", 1 },
        { "Yellow:", 0, -100, 100, "%", 1 },
        { "Black:", 0, -100, 100, "%", 1 },
        SLB("Greens"),
        { "Cyan:", 0, -100, 100, "%", 1 },
        { "Magenta:", 0, -100, 100, "%", 1 },
        { "Yellow:", 0, -100, 100, "%", 1 },
        { "Black:", 0, -100, 100, "%", 1 },
        SLB("Cyans"),
        { "Cyan:", 0, -100, 100, "%", 1 },
        { "Magenta:", 0, -100, 100, "%", 1 },
        { "Yellow:", 0, -100, 100, "%", 1 },
        { "Black:", 0, -100, 100, "%", 1 },
        SLB("Blues"),
        { "Cyan:", 0, -100, 100, "%", 1 },
        { "Magenta:", 0, -100, 100, "%", 1 },
        { "Yellow:", 0, -100, 100, "%", 1 },
        { "Black:", 0, -100, 100, "%", 1 },
        SLB("Magentas"),
        { "Cyan:", 0, -100, 100, "%", 1 },
        { "Magenta:", 0, -100, 100, "%", 1 },
        { "Yellow:", 0, -100, 100, "%", 1 },
        { "Black:", 0, -100, 100, "%", 1 },
        SLB("Whites"),
        { "Cyan:", 0, -100, 100, "%", 1 },
        { "Magenta:", 0, -100, 100, "%", 1 },
        { "Yellow:", 0, -100, 100, "%", 1 },
        { "Black:", 0, -100, 100, "%", 1 },
        SLB("Neutrals"),
        { "Cyan:", 0, -100, 100, "%", 1 },
        { "Magenta:", 0, -100, 100, "%", 1 },
        { "Yellow:", 0, -100, 100, "%", 1 },
        { "Black:", 0, -100, 100, "%", 1 },
        SLB("Blacks"),
        { "Cyan:", 0, -100, 100, "%", 1 },
        { "Magenta:", 0, -100, 100, "%", 1 },
        { "Yellow:", 0, -100, 100, "%", 1 },
        { "Black:", 0, -100, 100, "%", 1 },
        { "Method:", 0, DLG_CHOICE, DLG_CHOICE, "Relative|Absolute", 1 } },
      { 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 }, FALSE, NULL, run_selcolor, NULL },
    { CMD_ADJ_SHADOWHI, "Shadows/Highlights", 7,
      { SLB("Shadows"), { "Amount:", 0, 0, 100, "%", 1 }, { "Tone:", 0, 0, 100, "%", 1 },
        SLB("Highlights"), { "Amount:", 0, 0, 100, "%", 1 }, { "Tone:", 0, 0, 100, "%", 1 },
        { "Radius:", 0, 1, 200, "px", 1 } },
      { 0, 35, 50, 0, 0, 50, 30 }, FALSE, margin_shadowhi, run_shadowhi, NULL },
    { CMD_ADJ_EQUALIZE, "Equalize", 0, { { 0 } }, { 0 }, FALSE, NULL, run_equalize, NULL },
    { CMD_AUTO_TONE, "Auto Tone", 0, { { 0 } }, { 0 }, FALSE, NULL, run_auto, NULL },
    { CMD_AUTO_CONTRAST, "Auto Contrast", 0, { { 0 } }, { 1 }, FALSE, NULL, run_auto, NULL },
    { CMD_AUTO_COLOR, "Auto Color", 0, { { 0 } }, { 2 }, FALSE, NULL, run_auto, NULL },
    /* Filterpaket */
    { CMD_FLT_TWIRL, "Twirl", 1, { { "Angle:", 0, -999, 999, "°", 1 } }, { 50 }, TRUE, NULL, run_twirl, NULL },
    { CMD_FLT_PINCH, "Pinch", 1, { { "Amount:", 0, -100, 100, "%", 1 } }, { 50 }, TRUE, NULL, run_pinch, NULL },
    { CMD_FLT_SPHERIZE, "Spherize", 1, { { "Amount:", 0, -100, 100, "%", 1 } }, { 100 }, TRUE, NULL, run_spherize, NULL },
    { CMD_FLT_RIPPLE, "Ripple", 2,
      { { "Amount:", 0, -999, 999, "%", 1 }, { "Size:", 0, DLG_CHOICE, DLG_CHOICE, "Small|Medium|Large", 1 } },
      { 100, 1 }, TRUE, NULL, run_ripple, NULL },
    { CMD_FLT_WAVE, "Wave", 3,
      { { "Wavelength:", 0, 2, 999, "px", 1 }, { "Amplitude:", 0, 1, 999, "px", 1 },
        { "Type:", 0, DLG_CHOICE, DLG_CHOICE, "Sine|Triangle|Square", 1 } },
      { 60, 10, 0 }, TRUE, NULL, run_wave, NULL },
    { CMD_FLT_POLAR, "Polar Coordinates", 1,
      { { "Mode:", 0, DLG_CHOICE, DLG_CHOICE, "Rectangular to Polar|Polar to Rectangular", 1 } },
      { 0 }, TRUE, NULL, run_polar, NULL },
    { CMD_FLT_CLOUDS, "Clouds", 0, { { 0 } }, { 0 }, FALSE, NULL, run_clouds, NULL },
    { CMD_FLT_DIFFCLOUDS, "Difference Clouds", 0, { { 0 } }, { 1 }, FALSE, NULL, run_clouds, NULL },
    { CMD_FLT_OILPAINT, "Oil Paint", 2,
      { { "Radius:", 0, 1, 10, "px", 1 }, { "Levels:", 0, 2, 64, "", 1 } },
      { 3, 20 }, TRUE, margin_oil, run_oil, NULL },
    { CMD_FLT_WIND, "Wind", 2,
      { { "Strength:", 0, 1, 100, "px", 1 }, { "Direction:", 0, DLG_CHOICE, DLG_CHOICE, "From the Right|From the Left", 1 } },
      { 20, 0 }, FALSE, margin_wind, run_wind, NULL },
    { CMD_FLT_SOLARIZE, "Solarize", 0, { { 0 } }, { 0 }, FALSE, NULL, run_solarize, NULL },
    { CMD_FLT_DIFFUSE, "Diffuse", 0, { { 0 } }, { 0 }, FALSE, margin_diffuse, run_diffuse, NULL },
    { CMD_FLT_MINIMUM, "Minimum", 1, { { "Radius:", 0, 1, 50, "px", 1 } }, { 1 }, TRUE, margin_minmax, run_minimum, NULL },
    { CMD_FLT_MAXIMUM, "Maximum", 1, { { "Radius:", 0, 1, 50, "px", 1 } }, { 1 }, TRUE, margin_minmax, run_maximum, NULL },
    { CMD_FLT_OFFSET, "Offset", 3,
      { { "Horizontal:", 0, -4000, 4000, "px", 1 }, { "Vertical:", 0, -4000, 4000, "px", 1 },
        { "Undefined Areas:", 0, DLG_CHOICE, DLG_CHOICE, "Wrap Around|Repeat Edge|Transparent", 1 } },
      { 50, 50, 0 }, FALSE, NULL, run_offset, NULL },
    { CMD_FLT_DESPECKLE, "Despeckle", 0, { { 0 } }, { 0 }, TRUE, margin_desp, run_despeckle, NULL },
    { CMD_FLT_DUST, "Dust & Scratches", 2,
      { { "Radius:", 0, 1, 16, "px", 1 }, { "Threshold:", 0, 0, 255, "", 1 } },
      { 1, 0 }, TRUE, margin_dust, run_dust, NULL },
    { CMD_FLT_AVERAGE, "Average", 0, { { 0 } }, { 0 }, TRUE, NULL, run_average, NULL },
    { CMD_FLT_BLUR, "Blur", 0, { { 0 } }, { 1 }, TRUE, margin_blur3, run_blur3, NULL },
    { CMD_FLT_BLURMORE, "Blur More", 0, { { 0 } }, { 3 }, TRUE, margin_blur3, run_blur3, NULL },
    { CMD_FLT_RADIAL, "Radial Blur", 2,
      { { "Amount:", 0, 1, 100, "", 1 }, { "Method:", 0, DLG_CHOICE, DLG_CHOICE, "Spin|Zoom", 1 } },
      { 10, 0 }, TRUE, NULL, run_radial, NULL },
    { CMD_FLT_CRYSTAL, "Crystallize", 1, { { "Cell Size:", 0, 3, 300, "px", 1 } }, { 10 }, FALSE, margin_crystal, run_crystal, NULL },
#undef SLB
#undef SCK
#undef SCO
};
#define NFILTERS (sizeof(filters) / sizeof(filters[0]))

static Filter *last_filter;
AdjInfo *adj_curves_target;     /* Curves-Dialog fuer eine Korrekturebene: Kurven live dorthin */

static void preview(void)
{
    char msg[48];
    ULONG t = now_us();
    LONG oldpri = SetTaskPri(FindTask(NULL), -1);   /* System bleibt bedienbar */
    fl_apply(cur);
    SetTaskPri(FindTask(NULL), oldpri);
    t = now_us() - t;
    sprintf(msg, "Preview: %ld ms", (long)(t / 1000));
    status_message(msg);
}

static void busy_ptr(BOOL on)
{
    if (on)
        SetWindowPointer(win, WA_BusyPointer, TRUE, TAG_DONE);
    else
        ClearPointer(win);
}

const char *filter_last_name(void)
{
    return last_filter ? last_filter->name : NULL;
}

void filter_command(LONG cmd)
{
    Filter *f = NULL;
    LONG i;
    BOOL ok = TRUE;

    if (cmd == CMD_FLT_LAST) {
        if (!(f = last_filter))
            return;
    } else
        for (i = 0; i < (LONG)NFILTERS; i++)
            if (filters[i].cmd == cmd)
                f = &filters[i];
    if (!f)
        return;
    if (!doc->layers[doc->active]->visible) {
        status_message("The layer is hidden");
        return;
    }
    if (!fl_begin()) {
        status_message("Not enough memory");
        return;
    }
    cur = f;
    for (i = 0; i < f->n; i++)
        f->sl[i].val = &f->val[i];
    if (f->cmd == CMD_ADJ_GRADMAP) {        /* wie Photoshop: Vordergrund -> Hintergrund */
        f->val[0] = (LONG)(fg_color & 0xFFFFFF);
        f->val[1] = (LONG)(bg_color & 0xFFFFFF);
    }

    if (f->custom && cmd != CMD_FLT_LAST) {
        ok = f->custom(preview);
    } else if (f->n && cmd != CMD_FLT_LAST) {
        ok = dialog_run(f->name, f->sl, f->n, preview);
    } else {
        LONG oldpri;
        busy_ptr(TRUE);
        oldpri = SetTaskPri(FindTask(NULL), -1);
        ok = fl_apply(f);
        SetTaskPri(FindTask(NULL), oldpri);
        busy_ptr(FALSE);
    }
    if (ok) {
        fl_commit(f->name);
        if (f->cmd == CMD_FLT_QUANT)
            quant_store();
        if (f->cmd >= CMD_FLT_GAUSS && !cmd_is_adjust(f->cmd))
            last_filter = f;
    } else
        fl_cancel();
    cur = NULL;
}

/* ---- Korrekturebenen ---- */

static Filter *adj_filter(LONG cmd)
{
    LONG i;
    for (i = 0; i < (LONG)NFILTERS; i++)
        if (filters[i].cmd == cmd)
            return &filters[i];
    return NULL;
}

/* Korrekturwerte aus einer Datei: nur echte Korrekturen, Werte in den Reglergrenzen,
 * Kurven mit 2..16 steigenden Punkten (sonst Division durch 0 / Stapelueberlauf) */
BOOL cmd_is_adjust(LONG cmd)
{
    return (cmd >= CMD_ADJ_BRICON && cmd <= CMD_ADJ_CURVES) ||
           (cmd >= CMD_ADJ2_FIRST && cmd <= CMD_ADJ2_LAST);
}

/* als Korrekturebene moeglich (Photoshop: nicht Shadows/Highlights, Equalize, Auto) */
static BOOL adj_layer_ok(LONG cmd)
{
    return (cmd >= CMD_ADJ_BRICON && cmd <= CMD_ADJ_CURVES) ||
           (cmd >= CMD_ADJ_EXPOSURE && cmd <= CMD_ADJ_SELCOLOR) || adjust_is_fill(cmd);
}

BOOL adjust_is_fill(LONG cmd)
{
    return cmd == CMD_FILL_SOLID || cmd == CMD_FILL_GRAD;
}

void fill_layer_px(const AdjInfo *a, ULONG *p, LONG ox, LONG oy)
{
    Filter *f = adj_filter(a->cmd);
    LONG vv[ADJ_NV];
    if (!f || !adjust_is_fill(a->cmd))
        return;
    memcpy(vv, a->v, sizeof(a->v));
    memcpy(vv + 6, a->x, sizeof(a->x));
    f->run(p, TILE_SIZE, TILE_SIZE, vv, ox, oy);
}

static LONG *adj_val(AdjInfo *a, LONG i)
{
    return i < 6 ? &a->v[i] : &a->x[i - 6];
}

void adjust_sanitize(AdjInfo *a)
{
    Filter *f = adj_layer_ok(a->cmd) ? adj_filter(a->cmd) : NULL;
    LONG i, k, c;
    if (!f) {
        adjust_defaults(a, CMD_ADJ_BRICON);
        return;
    }
    for (i = 0; i < f->n && i < ADJ_NV; i++) {
        LONG *v = adj_val(a, i), mn = f->sl[i].min, mx = f->sl[i].max;
        if (mn == DLG_CHECK && mx == DLG_CHECK)
            *v = *v != 0;
        else if (mn == DLG_COLOR && mx == DLG_COLOR)
            *v &= 0xFFFFFF;
        else if (mn == mx && mn < 0)
            ;
        else {
            if (*v < mn) *v = mn;
            if (*v > mx) *v = mx;
        }
    }
    for (c = 0; c < 3; c++) {
        LONG *l = a->lv[c];
        if (l[1] == 0)
            continue;           /* Kanal neutral */
        for (k = 0; k < 5; k++) {
            if (l[k] < 0) l[k] = 0;
            if (l[k] > 255 && k != 1) l[k] = 255;
        }
        if (l[1] < 10) l[1] = 10;
        if (l[1] > 999) l[1] = 999;
    }
    for (c = 0; c < 4; c++) {
        Curve *cv = &a->curves[c];
        BOOL bad = cv->n < 2 || cv->n > CURVE_MAXPTS;
        for (k = 0; !bad && k < cv->n; k++)
            if (cv->x[k] < 0 || cv->x[k] > 255 || cv->y[k] < 0 || cv->y[k] > 255 ||
                (k && cv->x[k] <= cv->x[k - 1]))
                bad = TRUE;
        if (bad) {
            cv->n = 2;
            cv->x[0] = cv->y[0] = 0;
            cv->x[1] = cv->y[1] = 255;
        }
    }
}

/* neue Korrektur mit Fenster statt Reglern im Properties-Panel */
BOOL adjust_has_dialog(LONG cmd)
{
    Filter *f = cmd >= CMD_ADJ2_FIRST ? adj_filter(cmd) : NULL;
    LONG i;
    if (!f)
        return FALSE;
    if (f->n > 6)
        return TRUE;
    for (i = 0; i < f->n; i++)
        if (f->sl[i].min == f->sl[i].max && f->sl[i].min < 0)
            return TRUE;
    return FALSE;
}

const char *adjust_name(LONG cmd)
{
    Filter *f = adj_filter(cmd);
    return f ? f->name : "Adjustment";
}

void adjust_defaults(AdjInfo *a, LONG cmd)
{
    static const LONG defs[][6] = {
        { 0, 0 }, { 0, 100, 255, 0, 255 }, { 0 }, { 0, 0, 0 }, { 0 }, { 0 }, { 128 }, { 4 }
    };
    static const LONG cmds[8] = { CMD_ADJ_BRICON, CMD_ADJ_LEVELS, CMD_ADJ_CURVES, CMD_ADJ_HUESAT,
                                  CMD_ADJ_DESAT, CMD_ADJ_INVERT, CMD_ADJ_THRESH, CMD_ADJ_POSTER };
    Curve save[4];
    LONG i;
    memset(a, 0, sizeof(*a));
    a->cmd = cmd;
    for (i = 0; i < 8; i++)
        if (cmds[i] == cmd)
            memcpy(a->v, defs[i], sizeof(a->v));
    memcpy(save, curves, sizeof(save));
    curves_reset();
    memcpy(a->curves, curves, sizeof(a->curves));
    memcpy(curves, save, sizeof(save));
    memset(a->lv, 0, sizeof(a->lv));
    if (cmd >= CMD_ADJ2_FIRST) {
        /* neue Korrekturen: Standardwerte aus der Filtertabelle */
        Filter *f = adj_filter(cmd);
        LONG i;
        for (i = 0; f && i < ADJ_NV; i++)
            *adj_val(a, i) = f->val[i];
        if (cmd == CMD_ADJ_GRADMAP) {
            a->v[0] = (LONG)(fg_color & 0xFFFFFF);
            a->v[1] = (LONG)(bg_color & 0xFFFFFF);
        }
    }
}

/* Korrektur auf n Pixel (ARGB straight) anwenden; Tabellen-Korrekturen werden
 * einmal je Einstellung ueber eine Graurampe berechnet */
static AdjInfo adj_cached;
static UBYTE adj_t[3][256];     /* R, G, B */
static BOOL adj_valid;

/* Tabellen-Korrekturen (Helligkeit/Kontrast, Tonwert, Kurven, Tontrennung):
 * je Kanal 256 Eintraege; sonst NULL */
const UBYTE *adjust_tables(const AdjInfo *a)
{
    Filter *f = adj_filter(a->cmd);
    LONG i;
    if (!f || !(a->cmd == CMD_ADJ_BRICON || a->cmd == CMD_ADJ_LEVELS || a->cmd == CMD_ADJ_CURVES ||
                a->cmd == CMD_ADJ_POSTER))
        return NULL;
    if (!adj_valid || memcmp(a, &adj_cached, sizeof(adj_cached))) {
        ULONG ramp[256];
        for (i = 0; i < 256; i++)
            ramp[i] = 0xFF000000 | ((ULONG)i * 0x010101);
        if (a->cmd == CMD_ADJ_CURVES) {
            Curve save[4];
            memcpy(save, curves, sizeof(save));
            memcpy(curves, a->curves, sizeof(save));
            f->run(ramp, 256, 1, a->v, 0, 0);
            memcpy(curves, save, sizeof(save));
        } else if (a->cmd == CMD_ADJ_LEVELS) {
            lv_cur = (const LONG (*)[5])a->lv;
            f->run(ramp, 256, 1, a->v, 0, 0);
            lv_cur = levels_ch;
        } else
            f->run(ramp, 256, 1, a->v, 0, 0);
        for (i = 0; i < 256; i++) {
            adj_t[0][i] = (UBYTE)(ramp[i] >> 16);
            adj_t[1][i] = (UBYTE)(ramp[i] >> 8);
            adj_t[2][i] = (UBYTE)ramp[i];
        }
        adj_cached = *a;
        adj_valid = TRUE;
    }
    return adj_t[0];
}

void adjust_apply(const AdjInfo *a, ULONG *p, LONG n)
{
    Filter *f = adj_filter(a->cmd);
    const UBYTE *t;
    LONG i;
    if (!f)
        return;
    if (a->cmd >= CMD_ADJ2_FIRST) {
        /* neue Korrekturen: alle Werte am Stueck (v, dann x) */
        LONG vv[ADJ_NV];
        if (!adj_layer_ok(a->cmd))
            return;
        memcpy(vv, a->v, sizeof(a->v));
        memcpy(vv + 6, a->x, sizeof(a->x));
        f->run(p, n, 1, vv, 0, 0);
        return;
    }
    if ((t = adjust_tables(a))) {
        const UBYTE *tr = t, *tg = t + 256, *tb = t + 512;
        for (i = 0; i < n; i++) {
            ULONG c = p[i];
            p[i] = (c & 0xFF000000) | ((ULONG)tr[(c >> 16) & 0xFF] << 16) |
                   ((ULONG)tg[(c >> 8) & 0xFF] << 8) | tb[c & 0xFF];
        }
        return;
    }
    if (a->cmd == CMD_ADJ_CURVES) {
        Curve save[4];
        memcpy(save, curves, sizeof(save));
        memcpy(curves, a->curves, sizeof(save));
        f->run(p, n, 1, a->v, 0, 0);
        memcpy(curves, save, sizeof(save));
    } else
        f->run(p, n, 1, a->v, 0, 0);
}

/* Dialog der Korrektur; Werte live in *a (Vorschau zeigt sie) */
BOOL adjust_dialog(AdjInfo *a, void (*prev)(void))
{
    Filter *f = adj_filter(a->cmd);
    DlgSlider sl[ADJ_NV];
    LONG i;
    BOOL ok;
    if (!f)
        return FALSE;
    if (a->cmd >= CMD_ADJ2_FIRST) {
        for (i = 0; i < f->n; i++) {
            sl[i] = f->sl[i];
            sl[i].val = adj_val(a, i);
        }
        return f->n ? dialog_run(f->name, sl, f->n, prev) : TRUE;
    }
    if (a->cmd == CMD_ADJ_LEVELS) {
        hist_below();
        return levels_dialog(a->v, a->lv, prev);
    }
    if (a->cmd == CMD_ADJ_CURVES) {
        Curve save[4];
        memcpy(save, curves, sizeof(save));
        memcpy(curves, a->curves, sizeof(save));
        adj_curves_target = a;
        hist_below();
        ok = curves_dialog(prev);
        adj_curves_target = NULL;
        if (ok)
            memcpy(a->curves, curves, sizeof(save));
        memcpy(curves, save, sizeof(save));
        return ok;
    }
    if (!f->n)
        return TRUE;            /* ohne Regler (Invert, Desaturate) */
    for (i = 0; i < f->n; i++) {
        sl[i] = f->sl[i];
        sl[i].val = &a->v[i];
    }
    return dialog_run(f->name, sl, f->n, prev);
}

/* fuer PERF: Filter mit Standardwerten ohne Dialog auf die aktive Ebene */
ULONG filter_perf(LONG cmd)
{
    Filter *f = adj_filter(cmd);
    ULONG t;
    LONG i;
    if (!f || !fl_begin())
        return 0;
    for (i = 0; i < f->n; i++)
        f->sl[i].val = &f->val[i];
    t = now_us();
    fl_apply(f);
    fl_commit(f->name);
    return now_us() - t;
}

/* Regler einer Korrektur (fuer das Properties-Panel); Rueckgabe: Anzahl */
LONG adjust_sliders(LONG cmd, DlgSlider *out)
{
    Filter *f = adj_filter(cmd);
    LONG i;
    if (!f || (f->custom && cmd != CMD_ADJ_LEVELS) || adjust_has_dialog(cmd) || f->n > 6)
        return 0;
    for (i = 0; i < f->n; i++)
        out[i] = f->sl[i];
    return f->n;
}

/* ==== Edit > Fade: das Ergebnis des letzten Schritts (Filter, Korrektur,
 * Malen, Fuellen) mit dem Zustand davor mischen. Die alten Kacheln stehen im
 * letzten Undo-Eintrag; Fade aendert diesen Eintrag (ein Rueckgaengig nimmt
 * beides zurueck). ==== */

static UndoRec *fade_u;
static Tile **fade_res;         /* Ergebnis des Schritts, je Eintrag */
static LONG fade_op = 100, fade_mode;
static const UBYTE fade_modes[8] = { BM_NORMAL, BM_MULTIPLY, BM_SCREEN, BM_OVERLAY, BM_SOFTLIGHT,
                                     BM_DIFFERENCE, BM_COLOR, BM_LUMINOSITY };

static UndoRec *fade_rec(void)
{
    UndoRec *u = doc ? doc->ucur : NULL;
    LONG i;
    if (!u || u->next || u->is_path || u->before || u->chain || u->has_ovf || u->on_mask ||
        u->no_alock || !u->layer || !u->n || !strncmp(u->name, "Fade", 4))
        return NULL;
    for (i = 0; i < doc->nlayers; i++)
        if (doc->layers[i] == u->layer)
            return u->layer->kind == LK_PIXEL ? u : NULL;
    return NULL;
}

BOOL fade_possible(void)
{
    return fade_rec() != NULL;
}

static void fade_apply(void)
{
    static ULONG row[TILE_SIZE], zero[TILE_SIZE];
    LONG k, y;
    UndoRec *u = fade_u;
    for (k = 0; k < u->n; k++) {
        LONG idx = u->idx[k];
        Tile *o = u->tiles[k], *r = fade_res[k], *t = u->layer->tiles[idx];
        if (!t) {
            if (!(t = tile_new()))
                continue;
            u->layer->tiles[idx] = t;
        }
        for (y = 0; y < TILE_SIZE; y++) {
            span_layer_first(row, o ? o->px + y * TILE_SIZE : zero, TILE_SIZE, 255);
            span_blend(row, r ? r->px + y * TILE_SIZE : zero, TILE_SIZE,
                       (ULONG)(fade_op * 255 + 50) / 100, fade_modes[fade_mode & 7]);
            span_unpremul(row, t->px + y * TILE_SIZE, TILE_SIZE);
        }
        tile_update_flag(doc, t, idx % doc->tw, idx / doc->tw);
        doc_mark_dirty(idx % doc->tw, idx / doc->tw);
    }
}

static void fade_preview(void)
{
    fade_apply();
    doc_process_dirty();
}

void edit_fade(void)
{
    UndoRec *u = fade_rec();
    LONG k, op0 = fade_op, md0 = fade_mode;
    char nm[32];
    DlgSlider ds[] = {
        { "Opacity:", &fade_op, 0, 100, "%", 1 },
        { "Mode:", &fade_mode, DLG_CHOICE, DLG_CHOICE,
          "Normal|Multiply|Screen|Overlay|Soft Light|Difference|Color|Luminosity", 1 },
    };
    if (!u) {
        status_message("Nothing to fade");
        return;
    }
    if (!(fade_res = AllocVec(u->n * sizeof(Tile *), MEMF_ANY | MEMF_CLEAR)))
        return;
    for (k = 0; k < u->n; k++) {
        Tile *t = u->layer->tiles[u->idx[k]];
        if (t && !(fade_res[k] = tile_clone(t)))
            goto out;
    }
    fade_u = u;
    fade_op = 100;
    fade_mode = 0;
    sprintf(nm, "Fade %.24s", u->name);
    if (dialog_run(nm, ds, 2, fade_preview)) {
        fade_apply();
        strcpy(u->name, nm);
    } else {
        /* Ergebnis zurueck */
        for (k = 0; k < u->n; k++) {
            LONG idx = u->idx[k];
            Tile *t = u->layer->tiles[idx];
            if (t)
                FreeVec(t);
            u->layer->tiles[idx] = fade_res[k];
            fade_res[k] = NULL;
            doc_mark_dirty(idx % doc->tw, idx / doc->tw);
        }
        fade_op = op0;
        fade_mode = md0;
    }
out:
    for (k = 0; k < u->n; k++)
        if (fade_res[k])
            FreeVec(fade_res[k]);
    FreeVec(fade_res);
    fade_res = NULL;
    fade_u = NULL;
}
