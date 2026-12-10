/*
 * fx.c - Ebenenstile: Schlagschatten, Schein nach aussen, Kontur
 *
 * Nicht-destruktiv: Aus dem Alpha der Ebene (mit Maske) entstehen je Effekt
 * Kacheln in l->fxc[] (nur Alpha; Farbe/Verlauf setzt fx_tile_px ein). Beim
 * Zusammensetzen liegen sie unter der Ebene (Schatten: Multiplizieren,
 * Schein: Negativ multiplizieren, Kontur: Normal).
 * Neu gerechnet wird nur um geaenderte Kacheln herum (Umriss der
 * schmutzigen Kacheln plus Effektradius); fx_valid = FALSE erzwingt alles.
 */
#include <exec/types.h>
#include <exec/memory.h>
#include <proto/exec.h>
#include <string.h>
#include "apx.h"

const UBYTE fx_mode[FX_COUNT] = { BM_MULTIPLY, BM_SCREEN, BM_NORMAL, BM_NORMAL, BM_NORMAL,
                                  BM_MULTIPLY, BM_SCREEN, BM_MULTIPLY, BM_MULTIPLY, BM_SCREEN };

/* irgendein Effekt eingeschaltet (auch wenn ausgeblendet) */
static BOOL fx_any(const LayerFx *f)
{
    return f && (f->sh_on || f->gl_on || f->st_on || f->is_on || f->ig_on || f->bv_on ||
                 f->sa_on || f->co_on || f->go_on);
}

BOOL fx_active(const LayerFx *f)
{
    return fx_any(f) && !f->hidden;
}

static LONG fx_radius(const LayerFx *f)
{
    LONG r = 0;
    if (f->sh_on)
        r = f->sh_dist + f->sh_size;
    if (f->gl_on && f->gl_size > r)
        r = f->gl_size;
    if (f->st_on && f->st_size > r)
        r = f->st_size;
    if (f->is_on && f->is_dist + f->is_size > r)
        r = f->is_dist + f->is_size;
    if (f->ig_on && f->ig_size > r)
        r = f->ig_size;
    if (f->bv_on && f->bv_size + 2 > r)
        r = f->bv_size + 2;
    if (f->sa_on && f->sa_dist + f->sa_size > r)
        r = f->sa_dist + f->sa_size;
    return r + 2;
}

void fx_free_cache(Layer *l, Doc *d)
{
    LONG k, i;
    for (k = 0; k < FX_COUNT; k++)
        if (l->fxc[k]) {
            for (i = 0; i < d->tw * d->th; i++)
                if (l->fxc[k][i])
                    FreeVec(l->fxc[k][i]);
            FreeVec(l->fxc[k]);
            l->fxc[k] = NULL;
        }
    if (l->fx_hash) {
        FreeVec(l->fx_hash);
        l->fx_hash = NULL;
    }
    l->fx_valid = FALSE;
}

/* Effekt-Alpha (Puffer bx0/by0, Breite bw) in die Kacheln tx0..tx1/ty0..ty1 */
static const LayerFx *st_grad;  /* gesetzt: Farbe aus der Verlaufsueberlagerung */
static const LONG *st_box;      /* Rechteck des Verlaufs */

/* Farbe des Verlaufs an (x,y): ueber die ganze Arbeitsflaeche, Winkel wie
 * Photoshop (90 Grad = unten nach oben), 16.16 Festkomma je Zeile */
static void grad_row(ULONG *p, const UBYTE *b, LONG x0, LONG y, LONG n, ULONG op)
{
    const LayerFx *f = st_grad;
    float a = f->go_angle * (3.14159265f / 180.0f), ca = cosf(a), sa = -sinf(a);
    float bw = (float)(st_box[2] - st_box[0]), bh = (float)(st_box[3] - st_box[1]);
    float cx = st_box[0] + bw * 0.5f, cy = st_box[1] + bh * 0.5f;
    float ext = (bw * 0.5f) * (ca < 0 ? -ca : ca) + (bh * 0.5f) * (sa < 0 ? -sa : sa), t0;
    ULONG c0 = f->go_reverse ? f->go_c1 : f->go_c0, c1 = f->go_reverse ? f->go_c0 : f->go_c1;
    LONG r0 = (c0 >> 16) & 0xFF, g0 = (c0 >> 8) & 0xFF, b0 = c0 & 0xFF;
    LONG dr = (LONG)((c1 >> 16) & 0xFF) - r0, dg = (LONG)((c1 >> 8) & 0xFF) - g0, db = (LONG)(c1 & 0xFF) - b0;
    LONG t, dt, x;
    if (ext < 1.0f)
        ext = 1.0f;
    t0 = ((x0 + 0.5f - cx) * ca + (y + 0.5f - cy) * sa) / (2.0f * ext) + 0.5f;
    t = (LONG)(t0 * 65536.0f);
    dt = (LONG)(ca / (2.0f * ext) * 65536.0f);
    for (x = 0; x < n; x++, t += dt) {
        LONG k = t < 0 ? 0 : t > 65535 ? 256 : t >> 8;
        p[x] = (((b[x] * op) >> 8) << 24) | ((ULONG)(r0 + (dr * k >> 8)) << 16) |
               ((ULONG)(g0 + (dg * k >> 8)) << 8) | (ULONG)(b0 + (db * k >> 8));
    }
}

static void store(FxTile **arr, const UBYTE *buf, LONG bx0, LONG by0, LONG bw,
                  LONG tx0, LONG ty0, LONG tx1, LONG ty1, ULONG color, LONG opacity, BOOL on)
{
    LONG tx, ty, x, y;
    ULONG op = opacity * 255 / 100;
    op += op >> 7;
    (void)color;
    for (ty = ty0; ty <= ty1; ty++)
        for (tx = tx0; tx <= tx1; tx++) {
            LONG idx = ty * doc->tw + tx, ox = tx << TILE_SHIFT, oy = ty << TILE_SHIFT;
            LONG vw = doc->w - ox, vh = doc->h - oy;
            FxTile *t = arr[idx];
            ULONG any = 0, and_a = 0xFF, or_a = 0;
            LONG x0 = TILE_SIZE, y0 = TILE_SIZE, x1 = 0, y1 = 0;
            if (vw > TILE_SIZE) vw = TILE_SIZE;
            if (vh > TILE_SIZE) vh = TILE_SIZE;
            if (on) {
                for (y = 0; y < vh && !any; y++) {
                    const UBYTE *b = buf + (oy + y - by0) * bw + (ox - bx0);
                    for (x = 0; x < vw; x++)
                        any |= b[x];
                }
                any = any && op;
            }
            if (!any) {
                if (t) {
                    FreeVec(t);
                    arr[idx] = NULL;
                }
                continue;
            }
            if (!t && !(t = arr[idx] = AllocVec(sizeof(FxTile), MEMF_ANY | MEMF_CLEAR)))
                continue;
            for (y = 0; y < vh; y++) {
                const UBYTE *b = buf + (oy + y - by0) * bw + (ox - bx0);
                UBYTE *p = t->a + (y << TILE_SHIFT);
                ULONG ro = 0;
                for (x = 0; x < vw; x++) {
                    ULONG a = (b[x] * op) >> 8;
                    p[x] = (UBYTE)a;
                    and_a &= a;
                    ro |= a;
                    if (a) {
                        if (x < x0) x0 = x;
                        if (x >= x1) x1 = x + 1;
                    }
                }
                if (ro) {
                    if (y < y0) y0 = y;
                    y1 = y + 1;
                }
                or_a |= ro;
            }
            t->flag = !or_a ? TF_EMPTY : (and_a == 0xFF ? TF_OPAQUE : TF_MIX);
            if (!or_a)
                x0 = y0 = x1 = y1 = 0;
            t->bx0 = (UBYTE)x0; t->by0 = (UBYTE)y0; t->bx1 = (UBYTE)x1; t->by1 = (UBYTE)y1;
        }
}

/* Farbe eines Effekts (ausser Verlaufsueberlagerung) */
static ULONG fx_color(const LayerFx *f, LONG k)
{
    switch (k) {
    case FX_SHADOW: return f->sh_color;
    case FX_GLOW: return f->gl_color;
    case FX_STROKE: return f->st_color;
    case FX_COLOROV: return f->co_color;
    case FX_SATIN: return f->sa_color;
    case FX_IGLOW: return f->ig_color;
    case FX_ISHADOW: return f->is_color;
    case FX_BEVHI: return 0xFFFFFF;
    default: return 0x000000;   /* FX_BEVSH */
    }
}

const ULONG *fx_tile_px(Layer *l, LONG k, LONG idx, LONG slot, LONG *flag, LONG *bb)
{
    static ULONG buf[FX_COUNT][TILE_PIX];
    FxTile *t = l->fxc[k] ? l->fxc[k][idx] : NULL;
    ULONG *p = buf[slot], c;
    LONG x, y, ox, oy, x0 = 0, y0 = 0, x1 = TILE_SIZE, y1 = TILE_SIZE;
    if (!t || t->flag == TF_EMPTY || !l->fx)
        return NULL;
    *flag = t->flag;
    if (bb) {
        bb[0] = x0 = t->bx0; bb[1] = y0 = t->by0;
        bb[2] = x1 = t->bx1; bb[3] = y1 = t->by1;
    }
    if (k == FX_GRADOV) {
        ox = (idx % doc->tw) << TILE_SHIFT;
        oy = (idx / doc->tw) << TILE_SHIFT;
        st_grad = l->fx;
        st_box = l->go_box;
        for (y = y0; y < y1; y++)
            grad_row(p + (y << TILE_SHIFT) + x0, t->a + (y << TILE_SHIFT) + x0, ox + x0, oy + y, x1 - x0, 256);
        st_grad = NULL;
        return p;
    }
    c = fx_color(l->fx, k) & 0xFFFFFF;
    for (y = y0; y < y1; y++) {
        ULONG *q = p + (y << TILE_SHIFT);
        const UBYTE *a = t->a + (y << TILE_SHIFT);
        for (x = x0; x < x1; x++)
            q[x] = ((ULONG)a[x] << 24) | c;
    }
    return p;
}

/* eine Stufe Dilatation: 3x3-Quadrat oder Kreuz (abwechselnd ~ Achteck) */
static BOOL dilate1(const UBYTE *s, UBYTE *d, LONG w, LONG h, BOOL square)
{
    LONG x, y;
    BOOL ch = FALSE;
    for (y = 0; y < h; y++) {
        const UBYTE *r = s + y * w, *u = y > 0 ? r - w : r, *dn = y < h - 1 ? r + w : r;
        UBYTE *o = d + y * w;
        for (x = 0; x < w; x++) {
            LONG xl = x > 0 ? x - 1 : x, xr = x < w - 1 ? x + 1 : x;
            UBYTE m = r[x];
            if (r[xl] > m) m = r[xl];
            if (r[xr] > m) m = r[xr];
            if (u[x] > m) m = u[x];
            if (dn[x] > m) m = dn[x];
            if (square) {
                if (u[xl] > m) m = u[xl];
                if (u[xr] > m) m = u[xr];
                if (dn[xl] > m) m = dn[xl];
                if (dn[xr] > m) m = dn[xr];
            }
            ch |= m != r[x];
            o[x] = m;
        }
    }
    return ch;
}

/* d = s um (dx,dy) verschoben; ausserhalb des Puffers fill */
static void shift(const UBYTE *s, UBYTE *d, LONG w, LONG h, LONG dx, LONG dy, UBYTE fillv)
{
    LONG x, y;
    for (y = 0; y < h; y++) {
        LONG sy = y - dy;
        UBYTE *o = d + y * w;
        if (sy < 0 || sy >= h) {
            memset(o, fillv, w);
            continue;
        }
        for (x = 0; x < w; x++) {
            LONG sx = x - dx;
            o[x] = sx >= 0 && sx < w ? s[sy * w + sx] : fillv;
        }
    }
}

/* Effekt auf das Alpha der Ebene begrenzen */
static void inside(UBYTE *t, const UBYTE *a, LONG n)
{
    LONG k;
    for (k = 0; k < n; k++)
        t[k] = (UBYTE)((t[k] * a[k] * 257 + 0x8080) >> 16);
}

static void blur3(UBYTE *b, LONG w, LONG h, LONG size)
{
    LONG r = (size + 2) / 3, k;
    if (size < 1)
        return;
    for (k = 0; k < 3; k++)
        mask_blur(b, w, 0, 0, w, h, r);
}

/* Effekte der Ebene fuer die Kacheln tx0..tx1/ty0..ty1 neu rechnen */
static void fx_update(Layer *l, LONG tx0, LONG ty0, LONG tx1, LONG ty1)
{
    LayerFx *f = l->fx;
    LONG R = fx_radius(f), n = doc->tw * doc->th, k, x, y;
    LONG X0 = tx0 << TILE_SHIFT, Y0 = ty0 << TILE_SHIFT;
    LONG X1 = (tx1 + 1) << TILE_SHIFT, Y1 = (ty1 + 1) << TILE_SHIFT;
    LONG bx0, by0, bx1, by1, bw, bh;
    UBYTE *a, *t1, *t2, *t3 = NULL;

    LONG cx0 = doc->tw, cy0 = doc->th, cx1 = -1, cy1 = -1, rt, tx, ty;

    for (k = 0; k < FX_COUNT; k++)
        if (!l->fxc[k] && !(l->fxc[k] = AllocVec(n * sizeof(FxTile *), MEMF_ANY | MEMF_CLEAR)))
            return;
    /* Verlauf: Arbeitsflaeche oder Umriss der Ebene; aendert der sich, alles neu zeichnen */
    if (f->go_on) {
        LONG b[4] = { 0, 0, doc->w, doc->h };
        if (f->go_align && !layer_bounds(l, &b[0], &b[1], &b[2], &b[3])) {
            b[0] = b[1] = 0; b[2] = doc->w; b[3] = doc->h;
        }
        if (b[2] <= b[0]) b[2] = b[0] + 1;
        if (b[3] <= b[1]) b[3] = b[1] + 1;
        if (memcmp(b, l->go_box, sizeof(b))) {
            CopyMem(b, l->go_box, sizeof(b));
            doc_mark_all_dirty();
        }
    }
    /* nur um den Inhalt der Ebene herum rechnen; ausserhalb ist alles leer */
    for (ty = 0; ty < doc->th; ty++)
        for (tx = 0; tx < doc->tw; tx++) {
            Tile *t = l->tiles[ty * doc->tw + tx];
            if (t && t->flag != TF_EMPTY) {
                if (tx < cx0) cx0 = tx;
                if (tx > cx1) cx1 = tx;
                if (ty < cy0) cy0 = ty;
                if (ty > cy1) cy1 = ty;
            }
        }
    rt = (R + TILE_SIZE - 1) >> TILE_SHIFT;
    cx0 -= rt; cy0 -= rt; cx1 += rt; cy1 += rt;
    for (ty = ty0; ty <= ty1; ty++)
        for (tx = tx0; tx <= tx1; tx++)
            if (tx < cx0 || tx > cx1 || ty < cy0 || ty > cy1)
                for (k = 0; k < FX_COUNT; k++)
                    if (l->fxc[k][ty * doc->tw + tx]) {
                        FreeVec(l->fxc[k][ty * doc->tw + tx]);
                        l->fxc[k][ty * doc->tw + tx] = NULL;
                    }
    if (tx0 < cx0) tx0 = cx0;
    if (ty0 < cy0) ty0 = cy0;
    if (tx1 > cx1) tx1 = cx1;
    if (ty1 > cy1) ty1 = cy1;
    if (tx0 > tx1 || ty0 > ty1)
        return;
    X0 = tx0 << TILE_SHIFT;
    Y0 = ty0 << TILE_SHIFT;
    X1 = (tx1 + 1) << TILE_SHIFT;
    Y1 = (ty1 + 1) << TILE_SHIFT;
    if (X1 > doc->w) X1 = doc->w;
    if (Y1 > doc->h) Y1 = doc->h;
    bx0 = X0 - R > 0 ? X0 - R : 0;
    by0 = Y0 - R > 0 ? Y0 - R : 0;
    bx1 = X1 + R < doc->w ? X1 + R : doc->w;
    by1 = Y1 + R < doc->h ? Y1 + R : doc->h;
    bw = bx1 - bx0;
    bh = by1 - by0;
    a = AllocVec(bw * bh, MEMF_ANY);
    t1 = AllocVec(bw * bh, MEMF_ANY);
    t2 = AllocVec(bw * bh, MEMF_ANY);
    t3 = AllocVec(bw * bh, MEMF_ANY);
    if (!a || !t1 || !t2 || !t3)
        goto out;

    /* Alpha der Ebene, mit Maske */
    for (y = by0; y < by1; y++) {
        UBYTE *d = a + (y - by0) * bw;
        for (x = bx0; x < bx1; x++) {
            LONG idx = (y >> TILE_SHIFT) * doc->tw + (x >> TILE_SHIFT);
            LONG o = ((y & TILE_MASK) << TILE_SHIFT) | (x & TILE_MASK);
            Tile *t = l->tiles[idx];
            ULONG v = t ? t->px[o] >> 24 : 0;
            if (v && l->mask && l->mask_on && mask_tile(l, idx))
                v = (v * (mask_tile(l, idx)->px[o] & 0xFF) * 257 + 0x8080) >> 16;
            d[x - bx0] = (UBYTE)v;
        }
    }

    /* Schlagschatten: versetzt und weichgezeichnet */
    if (f->sh_on) {
        float ang = f->sh_angle * (3.14159265f / 180.0f);
        LONG dx = (LONG)floorf(-cosf(ang) * f->sh_dist + 0.5f);
        LONG dy = (LONG)floorf(sinf(ang) * f->sh_dist + 0.5f);
        for (y = 0; y < bh; y++)
            for (x = 0; x < bw; x++) {
                LONG sx = x - dx, sy = y - dy;
                t1[y * bw + x] = (sx >= 0 && sy >= 0 && sx < bw && sy < bh) ? a[sy * bw + sx] : 0;
            }
        blur3(t1, bw, bh, f->sh_size);
    }
    store(l->fxc[FX_SHADOW], t1, bx0, by0, bw, tx0, ty0, tx1, ty1, f->sh_color, f->sh_opacity, f->sh_on);

    /* Schein: weichgezeichnet und verstaerkt */
    if (f->gl_on) {
        CopyMem(a, t1, bw * bh);
        blur3(t1, bw, bh, f->gl_size);
        for (k = 0; k < bw * bh; k++)
            t1[k] = t1[k] >= 128 ? 255 : t1[k] * 2;
    }
    store(l->fxc[FX_GLOW], t1, bx0, by0, bw, tx0, ty0, tx1, ty1, f->gl_color, f->gl_opacity, f->gl_on);

    /* Kontur aussen: Alpha um size Pixel ausgedehnt (liegt unter der Ebene) */
    if (f->st_on) {
        CopyMem(a, t1, bw * bh);
        for (k = 0; k < f->st_size; k++) {
            if (!dilate1(t1, t2, bw, bh, k & 1))
                break;          /* nichts mehr zu wachsen (z. B. ganz deckend) */
            CopyMem(t2, t1, bw * bh);
        }
    }
    store(l->fxc[FX_STROKE], t1, bx0, by0, bw, tx0, ty0, tx1, ty1, f->st_color, f->st_opacity, f->st_on);

    /* ---- auf der Ebene (Alpha der Ebene begrenzt alles) ---- */

    /* Verlaufs- und Farbueberlagerung */
    store(l->fxc[FX_GRADOV], a, bx0, by0, bw, tx0, ty0, tx1, ty1, 0, f->go_opacity, f->go_on);
    store(l->fxc[FX_COLOROV], a, bx0, by0, bw, tx0, ty0, tx1, ty1, f->co_color, f->co_opacity, f->co_on);

    /* Glanz: Differenz zweier gegeneinander versetzter Kopien, weich */
    if (f->sa_on) {
        float ang = f->sa_angle * (3.14159265f / 180.0f);
        LONG dx = (LONG)floorf(cosf(ang) * f->sa_dist + 0.5f), dy = (LONG)floorf(-sinf(ang) * f->sa_dist + 0.5f);
        shift(a, t1, bw, bh, dx, dy, 0);
        shift(a, t2, bw, bh, -dx, -dy, 0);
        for (k = 0; k < bw * bh; k++)
            t1[k] = t1[k] > t2[k] ? t1[k] - t2[k] : t2[k] - t1[k];
        blur3(t1, bw, bh, f->sa_size);
        inside(t1, a, bw * bh);
    }
    store(l->fxc[FX_SATIN], t1, bx0, by0, bw, tx0, ty0, tx1, ty1, f->sa_color, f->sa_opacity, f->sa_on);

    /* Schein nach innen: vom Rand her weich nach innen */
    if (f->ig_on) {
        for (k = 0; k < bw * bh; k++)
            t1[k] = 255 - a[k];
        /* etwas breiter als die anderen Effekte (an Photoshop gemessen: Groesse 18 -> Radius 7) */
        if (f->ig_size > 0)
            for (k = 0; k < 3; k++)
                mask_blur(t1, bw, 0, 0, bw, bh, (f->ig_size * 2 + 2) / 5);
        for (k = 0; k < bw * bh; k++)
            t1[k] = t1[k] >= 128 ? 255 : t1[k] * 2;
        inside(t1, a, bw * bh);
    }
    store(l->fxc[FX_IGLOW], t1, bx0, by0, bw, tx0, ty0, tx1, ty1, f->ig_color, f->ig_opacity, f->ig_on);

    /* Schatten nach innen: versetztes Negativ, weich */
    if (f->is_on) {
        float ang = f->is_angle * (3.14159265f / 180.0f);
        LONG dx = (LONG)floorf(-cosf(ang) * f->is_dist + 0.5f), dy = (LONG)floorf(sinf(ang) * f->is_dist + 0.5f);
        for (k = 0; k < bw * bh; k++)
            t2[k] = 255 - a[k];
        shift(t2, t1, bw, bh, dx, dy, 255);
        blur3(t1, bw, bh, f->is_size);
        inside(t1, a, bw * bh);
    }
    store(l->fxc[FX_ISHADOW], t1, bx0, by0, bw, tx0, ty0, tx1, ty1, f->is_color, f->is_opacity, f->is_on);

    /* Abgeflachte Kante innen: Hoehe = weiches Alpha, Licht aus bv_angle (Hoehe 30 Grad) */
    if (f->bv_on) {
        float ang = f->bv_angle * (3.14159265f / 180.0f);
        LONG cq = (LONG)(-cosf(ang) * 256.0f), sq = (LONG)(sinf(ang) * 256.0f);
        LONG gain = (f->bv_size + 1) * f->bv_depth, x0, y0;
        CopyMem(a, t3, bw * bh);
        blur3(t3, bw, bh, f->bv_size);
        for (y0 = 0; y0 < bh; y0++) {
            const UBYTE *r = t3 + y0 * bw, *u = y0 > 0 ? r - bw : r, *dn = y0 < bh - 1 ? r + bw : r;
            for (x0 = 0; x0 < bw; x0++) {
                LONG i = y0 * bw + x0, gx, gy, v, al = a[i];
                if (!al) {
                    t1[i] = t2[i] = 0;
                    continue;
                }
                gx = (LONG)r[x0 < bw - 1 ? x0 + 1 : x0] - (LONG)r[x0 > 0 ? x0 - 1 : x0];
                gy = (LONG)dn[x0] - (LONG)u[x0];
                v = ((gx * cq + gy * sq) >> 8) * gain / 200;
                if (v > 255) v = 255;
                if (v < -255) v = -255;
                t1[i] = v > 0 ? (UBYTE)(v * al / 255) : 0;      /* Licht */
                t2[i] = v < 0 ? (UBYTE)(-v * al / 255) : 0;     /* Schatten */
            }
        }
    }
    store(l->fxc[FX_BEVHI], t1, bx0, by0, bw, tx0, ty0, tx1, ty1, 0xFFFFFF, f->bv_hi_op, f->bv_on);
    store(l->fxc[FX_BEVSH], t2, bx0, by0, bw, tx0, ty0, tx1, ty1, 0x000000, f->bv_sh_op, f->bv_on);
out:
    if (a) FreeVec(a);
    if (t1) FreeVec(t1);
    if (t2) FreeVec(t2);
    if (t3) FreeVec(t3);
}

/* vor dem Zusammensetzen (doc_process_dirty): Effekte nachziehen */
/* Pruefsumme dessen, wovon die Effekte an Kachel idx abhaengen (Alpha, Maske) */
static ULONG tile_hash(Layer *l, LONG idx)
{
    Tile *t = l->tiles[idx];
    const Tile *m = l->mask && l->mask_on ? mask_tile(l, idx) : NULL;
    ULONG h = 0x811C9DC5, i;
    if (t && t->flag != TF_EMPTY) {
        const ULONG *p = t->px;
        for (i = 0; i < TILE_PIX; i++)
            h = (h ^ (p[i] >> 24)) * 0x01000193;
    } else
        h = 1;
    if (m) {
        const ULONG *p = m->px;
        for (i = 0; i < TILE_PIX; i++)
            h = (h ^ (p[i] & 0xFF)) * 0x01000193;
    }
    return h;
}

void fx_process(void)
{
    LONG i, tx, ty, tx0 = doc->tw, ty0 = doc->th, tx1 = -1, ty1 = -1;
    BOOL any = FALSE;
    for (i = 0; i < doc->nlayers; i++)
        if (doc->layers[i]->visible && fx_active(doc->layers[i]->fx))
            any = TRUE;
    if (!any)
        return;
    for (ty = 0; ty < doc->th; ty++)
        for (tx = 0; tx < doc->tw; tx++)
            if (doc->dirty[ty * doc->tw + tx]) {
                if (tx < tx0) tx0 = tx;
                if (tx > tx1) tx1 = tx;
                if (ty < ty0) ty0 = ty;
                if (ty > ty1) ty1 = ty;
            }
    for (i = 0; i < doc->nlayers; i++) {
        Layer *l = doc->layers[i];
        LONG rt, a0, b0, a1, b1, c0, d0, c1, d1, k;
        if (!l->visible || !fx_active(l->fx)) {
            l->fx_valid = FALSE;    /* beim Einblenden ganz neu */
            continue;
        }
        if (!l->fx_valid || !l->fxc[0] || !l->fx_hash) {
            fx_update(l, 0, 0, doc->tw - 1, doc->th - 1);
            l->fx_valid = TRUE;
            if (!l->fx_hash)
                l->fx_hash = AllocVec(doc->tw * doc->th * sizeof(ULONG), MEMF_ANY);
            if (l->fx_hash)
                for (k = 0; k < doc->tw * doc->th; k++)
                    l->fx_hash[k] = tile_hash(l, k);
            doc_mark_all_dirty();
            continue;
        }
        if (tx1 < 0)
            continue;
        /* nur Kacheln, an denen sich diese Ebene geaendert hat */
        c0 = doc->tw; d0 = doc->th; c1 = d1 = -1;
        for (ty = ty0; ty <= ty1; ty++)
            for (tx = tx0; tx <= tx1; tx++) {
                LONG idx = ty * doc->tw + tx;
                ULONG h;
                if (!doc->dirty[idx])
                    continue;
                h = tile_hash(l, idx);
                if (h == l->fx_hash[idx])
                    continue;
                l->fx_hash[idx] = h;
                if (tx < c0) c0 = tx;
                if (tx > c1) c1 = tx;
                if (ty < d0) d0 = ty;
                if (ty > d1) d1 = ty;
            }
        if (c1 < 0)
            continue;
        rt = (fx_radius(l->fx) + TILE_SIZE - 1) >> TILE_SHIFT;
        a0 = c0 - rt > 0 ? c0 - rt : 0;
        b0 = d0 - rt > 0 ? d0 - rt : 0;
        a1 = c1 + rt < doc->tw - 1 ? c1 + rt : doc->tw - 1;
        b1 = d1 + rt < doc->th - 1 ? d1 + rt : doc->th - 1;
        fx_update(l, a0, b0, a1, b1);
        for (ty = b0; ty <= b1; ty++)
            for (tx = a0; tx <= a1; tx++)
                doc_mark_dirty(tx, ty);
    }
}

/* ---- Dialog ---- */

static Layer *fd_layer;
static LayerFx fd_edit;

static void fx_set(Layer *l, const LayerFx *f)
{
    if (fx_any(f)) {
        if (!l->fx && !(l->fx = AllocVec(sizeof(LayerFx), MEMF_ANY)))
            return;
        *l->fx = *f;
    } else if (l->fx) {
        FreeVec(l->fx);
        l->fx = NULL;
    }
    fx_free_cache(l, doc);
    doc_mark_all_dirty();
}

static void fd_preview(void)
{
    fx_set(fd_layer, &fd_edit);
    doc_process_dirty();        /* hier rechnen, damit die Zeit gemessen wird */
}

/* Stil aus einer Datei bis 0.7: die neuen Effekte haben dort lauter Nullen;
 * ausgeschaltete Effekte ohne Werte bekommen die Standardwerte */
static void fx_fill_defaults(LayerFx *f, const LayerFx *d)
{
    if (!f->is_on && !f->is_opacity && !f->is_size && !f->is_dist) {
        f->is_opacity = d->is_opacity; f->is_angle = d->is_angle; f->is_dist = d->is_dist;
        f->is_size = d->is_size; f->is_color = d->is_color;
    }
    if (!f->ig_on && !f->ig_opacity && !f->ig_size) {
        f->ig_opacity = d->ig_opacity; f->ig_size = d->ig_size; f->ig_color = d->ig_color;
    }
    if (!f->bv_on && !f->bv_hi_op && !f->bv_sh_op && !f->bv_size) {
        f->bv_depth = d->bv_depth; f->bv_size = d->bv_size; f->bv_angle = d->bv_angle;
        f->bv_hi_op = d->bv_hi_op; f->bv_sh_op = d->bv_sh_op;
    }
    if (!f->sa_on && !f->sa_opacity && !f->sa_size && !f->sa_dist) {
        f->sa_opacity = d->sa_opacity; f->sa_angle = d->sa_angle; f->sa_dist = d->sa_dist;
        f->sa_size = d->sa_size; f->sa_color = d->sa_color;
    }
    if (!f->co_on && !f->co_opacity) {
        f->co_opacity = d->co_opacity; f->co_color = d->co_color;
    }
    if (!f->go_on && !f->go_opacity) {
        f->go_opacity = d->go_opacity; f->go_angle = d->go_angle;
        f->go_c0 = d->go_c0; f->go_c1 = d->go_c1;
    }
    if (f->bv_depth < 1)
        f->bv_depth = d->bv_depth;
}

void fx_dialog(void)
{
    static const LayerFx defaults = {
        0, 75, 120, 5, 5, 0x000000,
        0, 75, 10, 0xFFFFBE,
        0, 3, 100, 0xFF0000,
        0, 75, 120, 5, 5, 0x000000,         /* Inner Shadow */
        0, 75, 10, 0xFFFFBE,                /* Inner Glow */
        0, 100, 5, 120, 75, 75,             /* Bevel & Emboss */
        0, 50, 19, 11, 14, 0x000000,        /* Satin */
        0, 100, 0xFF0000,                   /* Color Overlay */
        0, 100, 90, 0, 0x000000, 0xFFFFFF   /* Gradient Overlay */
    };
    LayerFx orig;
    BOOL had;
    UndoRec *u;
    DlgSlider ds[] = {
        { "Drop Shadow", &fd_edit.sh_on, DLG_CHECK, DLG_CHECK, "", 1 },
        { "Opacity:", &fd_edit.sh_opacity, 0, 100, "%", 1 },
        { "Angle:", &fd_edit.sh_angle, -180, 180, "°", 1 },
        { "Distance:", &fd_edit.sh_dist, 0, 100, "px", 1 },
        { "Size:", &fd_edit.sh_size, 0, 100, "px", 1 },
        { "Color:", (LONG *)&fd_edit.sh_color, DLG_COLOR, DLG_COLOR, "", 1 },
        { "Outer Glow", &fd_edit.gl_on, DLG_CHECK, DLG_CHECK, "", 1 },
        { "Opacity:", &fd_edit.gl_opacity, 0, 100, "%", 1 },
        { "Size:", &fd_edit.gl_size, 0, 100, "px", 1 },
        { "Color:", (LONG *)&fd_edit.gl_color, DLG_COLOR, DLG_COLOR, "", 1 },
        { "Stroke", &fd_edit.st_on, DLG_CHECK, DLG_CHECK, "", 1 },
        { "Size:", &fd_edit.st_size, 1, 50, "px", 1 },
        { "Opacity:", &fd_edit.st_opacity, 0, 100, "%", 1 },
        { "Color:", (LONG *)&fd_edit.st_color, DLG_COLOR, DLG_COLOR, "", 1 },
        { "Inner Shadow", &fd_edit.is_on, DLG_CHECK, DLG_CHECK, "", 1 },
        { "Opacity:", &fd_edit.is_opacity, 0, 100, "%", 1 },
        { "Angle:", &fd_edit.is_angle, -180, 180, "°", 1 },
        { "Distance:", &fd_edit.is_dist, 0, 100, "px", 1 },
        { "Size:", &fd_edit.is_size, 0, 100, "px", 1 },
        { "Color:", (LONG *)&fd_edit.is_color, DLG_COLOR, DLG_COLOR, "", 1 },
        { "Inner Glow", &fd_edit.ig_on, DLG_CHECK, DLG_CHECK, "", 1 },
        { "Opacity:", &fd_edit.ig_opacity, 0, 100, "%", 1 },
        { "Size:", &fd_edit.ig_size, 0, 100, "px", 1 },
        { "Color:", (LONG *)&fd_edit.ig_color, DLG_COLOR, DLG_COLOR, "", 1 },
        { "Bevel & Emboss", &fd_edit.bv_on, DLG_CHECK, DLG_CHECK, "", 1 },
        { "Depth:", &fd_edit.bv_depth, 1, 500, "%", 1 },
        { "Size:", &fd_edit.bv_size, 0, 100, "px", 1 },
        { "Angle:", &fd_edit.bv_angle, -180, 180, "°", 1 },
        { "Highlight:", &fd_edit.bv_hi_op, 0, 100, "%", 1 },
        { "Shadow:", &fd_edit.bv_sh_op, 0, 100, "%", 1 },
        { "Satin", &fd_edit.sa_on, DLG_CHECK, DLG_CHECK, "", 1 },
        { "Opacity:", &fd_edit.sa_opacity, 0, 100, "%", 1 },
        { "Angle:", &fd_edit.sa_angle, -180, 180, "°", 1 },
        { "Distance:", &fd_edit.sa_dist, 0, 100, "px", 1 },
        { "Size:", &fd_edit.sa_size, 0, 100, "px", 1 },
        { "Color:", (LONG *)&fd_edit.sa_color, DLG_COLOR, DLG_COLOR, "", 1 },
        { "Color Overlay", &fd_edit.co_on, DLG_CHECK, DLG_CHECK, "", 1 },
        { "Opacity:", &fd_edit.co_opacity, 0, 100, "%", 1 },
        { "Color:", (LONG *)&fd_edit.co_color, DLG_COLOR, DLG_COLOR, "", 1 },
        { "Gradient Overlay", &fd_edit.go_on, DLG_CHECK, DLG_CHECK, "", 1 },
        { "Opacity:", &fd_edit.go_opacity, 0, 100, "%", 1 },
        { "Angle:", &fd_edit.go_angle, -180, 180, "°", 1 },
        { "Start Color:", (LONG *)&fd_edit.go_c0, DLG_COLOR, DLG_COLOR, "", 1 },
        { "End Color:", (LONG *)&fd_edit.go_c1, DLG_COLOR, DLG_COLOR, "", 1 },
        { "Align with Layer", &fd_edit.go_align, DLG_CHECK, DLG_CHECK, "", 1 },
    };

    fd_layer = doc->layers[doc->active];
    had = fd_layer->fx != NULL;
    orig = had ? *fd_layer->fx : defaults;
    fd_edit = orig;
    if (!had)
        fd_edit.sh_on = 1;      /* neu: mit Schlagschatten beginnen */
    else
        fx_fill_defaults(&fd_edit, &defaults);
    fd_edit.hidden = 0;         /* Bearbeiten zeigt die Effekte wieder */
    if (!dialog_run("Layer Style", ds, sizeof(ds) / sizeof(ds[0]), fd_preview)) {
        fx_set(fd_layer, had ? &orig : NULL);
        return;
    }
    /* Undo: alten Zustand herstellen, Eintrag beginnen, neuen setzen */
    fx_set(fd_layer, had ? &orig : NULL);
    u = undo_begin_struct("Layer Style");
    fx_set(fd_layer, &fd_edit);
    undo_commit(u);
}

void fx_clear(void)
{
    Layer *l = doc->layers[doc->active];
    UndoRec *u;
    if (!l->fx)
        return;
    u = undo_begin_struct("Clear Layer Style");
    fx_set(l, NULL);
    undo_commit(u);
}

/* Werte aus einer Datei (.aps, PSD) auf die Dialoggrenzen begrenzen: negative
 * Groessen ergaeben einen negativen Effektrand (Lesen ausserhalb des Puffers) */
static LONG fx_clamp(LONG v, LONG lo, LONG hi)
{
    return v < lo ? lo : v > hi ? hi : v;
}

void fx_sanitize(LayerFx *f)
{
    f->sh_on = f->sh_on != 0;
    f->gl_on = f->gl_on != 0;
    f->st_on = f->st_on != 0;
    f->sh_opacity = fx_clamp(f->sh_opacity, 0, 100);
    f->sh_angle = fx_clamp(f->sh_angle, -180, 180);
    f->sh_dist = fx_clamp(f->sh_dist, 0, 100);
    f->sh_size = fx_clamp(f->sh_size, 0, 100);
    f->gl_opacity = fx_clamp(f->gl_opacity, 0, 100);
    f->gl_size = fx_clamp(f->gl_size, 0, 100);
    f->st_size = fx_clamp(f->st_size, 1, 50);
    f->st_opacity = fx_clamp(f->st_opacity, 0, 100);
    f->is_on = f->is_on != 0;
    f->ig_on = f->ig_on != 0;
    f->bv_on = f->bv_on != 0;
    f->sa_on = f->sa_on != 0;
    f->co_on = f->co_on != 0;
    f->go_on = f->go_on != 0;
    f->go_reverse = f->go_reverse != 0;
    f->go_align = f->go_align != 0;
    f->hidden = f->hidden != 0;
    f->is_opacity = fx_clamp(f->is_opacity, 0, 100);
    f->is_angle = fx_clamp(f->is_angle, -180, 180);
    f->is_dist = fx_clamp(f->is_dist, 0, 100);
    f->is_size = fx_clamp(f->is_size, 0, 100);
    f->ig_opacity = fx_clamp(f->ig_opacity, 0, 100);
    f->ig_size = fx_clamp(f->ig_size, 0, 100);
    f->bv_depth = fx_clamp(f->bv_depth, 1, 500);
    f->bv_size = fx_clamp(f->bv_size, 0, 100);
    f->bv_angle = fx_clamp(f->bv_angle, -180, 180);
    f->bv_hi_op = fx_clamp(f->bv_hi_op, 0, 100);
    f->bv_sh_op = fx_clamp(f->bv_sh_op, 0, 100);
    f->sa_opacity = fx_clamp(f->sa_opacity, 0, 100);
    f->sa_angle = fx_clamp(f->sa_angle, -180, 180);
    f->sa_dist = fx_clamp(f->sa_dist, 0, 100);
    f->sa_size = fx_clamp(f->sa_size, 0, 100);
    f->co_opacity = fx_clamp(f->co_opacity, 0, 100);
    f->go_opacity = fx_clamp(f->go_opacity, 0, 100);
    f->go_angle = fx_clamp(f->go_angle, -180, 180);
    f->is_color &= 0xFFFFFF;
    f->ig_color &= 0xFFFFFF;
    f->sa_color &= 0xFFFFFF;
    f->co_color &= 0xFFFFFF;
    f->go_c0 &= 0xFFFFFF;
    f->go_c1 &= 0xFFFFFF;
    memset(f->reserve, 0, sizeof(f->reserve));
}

/* ---- Stil kopieren / einfuegen, alle Effekte aus- und einblenden ---- */

static LayerFx fx_clip;
static BOOL fx_clip_ok;

BOOL fx_can_paste(void)
{
    return fx_clip_ok;
}

void fx_copy(void)
{
    Layer *l = doc->layers[doc->active];
    if (!l->fx)
        return;
    fx_clip = *l->fx;
    fx_clip.hidden = 0;
    fx_clip_ok = TRUE;
    status_message("Layer style copied");
}

void fx_paste(void)
{
    Layer *l = doc->layers[doc->active];
    UndoRec *u;
    if (!fx_clip_ok)
        return;
    if (l->kind != LK_PIXEL) {
        status_message("Layer styles work on pixel layers");
        return;
    }
    u = undo_begin_struct("Paste Layer Style");
    fx_set(l, &fx_clip);
    undo_commit(u);
}

/* wie Photoshop: sind Effekte sichtbar, alle ausblenden, sonst alle einblenden */
void fx_hide_all(void)
{
    LONG i;
    BOOL any_shown = FALSE, any = FALSE;
    UndoRec *u;
    for (i = 0; i < doc->nlayers; i++)
        if (doc->layers[i]->fx) {
            any = TRUE;
            if (!doc->layers[i]->fx->hidden)
                any_shown = TRUE;
        }
    if (!any) {
        status_message("No layer has a style");
        return;
    }
    u = undo_begin_struct(any_shown ? "Hide All Effects" : "Show All Effects");
    for (i = 0; i < doc->nlayers; i++) {
        Layer *l = doc->layers[i];
        if (l->fx) {
            l->fx->hidden = any_shown;
            fx_free_cache(l, doc);
        }
    }
    doc_mark_all_dirty();
    undo_commit(u);
}
