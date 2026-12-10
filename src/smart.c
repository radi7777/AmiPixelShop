/*
 * smart.c - Smart-Objekte: die Ebene behaelt ihr Originalbild und eine affine
 * Abbildung (Original -> Dokument). Transformieren rechnet aus dem Original neu,
 * dadurch verliert mehrfaches Skalieren/Drehen keine Schaerfe.
 *
 * Fuer alles andere ist die Ebene eine normale Pixelebene (ihre Kacheln zeigen
 * das aktuelle Ergebnis). Wer Pixel veraendert, rastert sie vorher
 * (doc_rasterize_text / undo_begin_target), wie Photoshop.
 *
 * Das Original liegt als Datei (PNG/JPEG aus der PSD, enc) und/oder entpackt
 * (px, vormultipliziert) vor. Entpackt wird erst beim ersten Transformieren und
 * nur fuer ein Original zur Zeit (Speicher); ohne Datei bleibt px.
 */
#include <exec/memory.h>
#include <proto/exec.h>
#include <string.h>
#include <math.h>
#include <stdlib.h>
#include "apx.h"
#include "stb_image.h"
#include "zlib.h"

static SmartSrc *dec_cache;
ULONG smart_t_render, smart_t_mask;     /* Messung (SMARTTEST): letzte Transformation, us */     /* zuletzt entpacktes Original mit Datei */

SmartSrc *smart_new(LONG w, LONG h, UBYTE *enc, LONG enclen, ULONG *px)
{
    SmartSrc *s = AllocVec(sizeof(SmartSrc), MEMF_ANY | MEMF_CLEAR);
    if (!s)
        return NULL;
    s->w = w;
    s->h = h;
    s->enc = enc;
    s->enclen = enclen;
    s->px = px;
    return s;
}

/* Originaldatei (Besitz geht ueber, AllocVec); NULL, wenn stb_image sie nicht kennt */
SmartSrc *smart_from_file(UBYTE *enc, LONG len)
{
    int w, h, n;
    SmartSrc *s;
    if (!stbi_info_from_memory(enc, len, &w, &h, &n) || w < 1 || h < 1 || w > 16000 || h > 16000 ||
        !(s = smart_new(w, h, enc, len, NULL))) {
        FreeVec(enc);
        return NULL;
    }
    return s;
}

void smart_ref(SmartSrc *s)
{
    if (s)
        s->refs++;
}

void smart_unref(SmartSrc *s)
{
    if (!s || --s->refs > 0)
        return;
    if (dec_cache == s)
        dec_cache = NULL;
    if (s->enc)
        FreeVec(s->enc);
    if (s->px)
        FreeVec(s->px);
    FreeVec(s);
}

void smart_set(Layer *l, SmartSrc *s)
{
    smart_ref(s);
    smart_unref(l->smart);
    l->smart = s;
}

static ULONG be32(const UBYTE *p)
{
    return ((ULONG)p[0] << 24) | ((ULONG)p[1] << 16) | ((ULONG)p[2] << 8) | p[3];
}

/* schneller Weg fuer PNG mit 8 Bit RGB/RGBA ohne Interlace: zlib-Inflate zeilenweise,
 * gleich vormultipliziert nach out. FALSE: anderes Format oder Fehler (dann stb_image) */
static BOOL png_fast(const UBYTE *p, LONG n, LONG w, LONG h, ULONG *out)
{
    LONG pos = 8, bpp, stride, y, x, cpos = 0, clen = 0;
    UBYTE *cur = NULL, *prev = NULL;
    z_stream zs;
    BOOL ok = FALSE;
    if (n < 33 || memcmp(p, "\x89PNG\r\n\x1a\n", 8) || be32(p + 12) != 0x49484452 ||
        (LONG)be32(p + 16) != w || (LONG)be32(p + 20) != h || p[24] != 8 || (p[25] != 2 && p[25] != 6) || p[28])
        return FALSE;
    bpp = p[25] == 6 ? 4 : 3;
    stride = w * bpp;
    if (!(cur = AllocVec(stride + 1, MEMF_ANY)) || !(prev = AllocVec(stride + 1, MEMF_ANY | MEMF_CLEAR))) {
        if (cur) FreeVec(cur);
        return FALSE;
    }
    memset(&zs, 0, sizeof(zs));
    if (inflateInit(&zs) != Z_OK) {
        FreeVec(cur);
        FreeVec(prev);
        return FALSE;
    }
    for (y = 0; y < h; y++) {
        UBYTE *t;
        ULONG *o = out + y * w;
        zs.next_out = cur;
        zs.avail_out = stride + 1;
        while (zs.avail_out) {
            int ret;
            if (!zs.avail_in) {         /* naechster IDAT-Block */
                for (;;) {
                    ULONG len, type;
                    if (pos + 12 > n)
                        goto done;
                    len = be32(p + pos);
                    type = be32(p + pos + 4);
                    if (len > (ULONG)(n - pos - 12))
                        goto done;
                    cpos = pos + 8;
                    clen = len;
                    pos += 12 + len;
                    if (type == 0x49444154 && len)      /* IDAT */
                        break;
                    if (type == 0x49454E44)             /* IEND */
                        goto done;
                }
                zs.next_in = (Bytef *)(p + cpos);
                zs.avail_in = clen;
            }
            ret = inflate(&zs, Z_NO_FLUSH);
            if (ret < 0 || (ret == Z_STREAM_END && zs.avail_out))
                goto done;
        }
        /* Filter rueckgaengig (prev[1..] = vorige Zeile) */
        {
            UBYTE f = cur[0], *c = cur + 1, *b = prev + 1;
            LONG i;
            switch (f) {
            case 0: break;
            case 1: for (i = bpp; i < stride; i++) c[i] += c[i - bpp]; break;
            case 2: for (i = 0; i < stride; i++) c[i] += b[i]; break;
            case 3:
                for (i = 0; i < bpp; i++) c[i] += b[i] >> 1;
                for (; i < stride; i++) c[i] += (c[i - bpp] + b[i]) >> 1;
                break;
            case 4:
                for (i = 0; i < bpp; i++) c[i] += b[i];
                for (; i < stride; i++) {
                    LONG a = c[i - bpp], bb = b[i], cc = b[i - bpp], pp = a + bb - cc;
                    LONG pa = pp > a ? pp - a : a - pp, pb = pp > bb ? pp - bb : bb - pp, pc = pp > cc ? pp - cc : cc - pp;
                    c[i] += pa <= pb && pa <= pc ? a : pb <= pc ? bb : cc;
                }
                break;
            default: goto done;
            }
            if (bpp == 4)
                for (x = 0; x < w; x++, c += 4) {
                    ULONG a = c[3];
                    if (a == 255)
                        o[x] = 0xFF000000 | ((ULONG)c[0] << 16) | ((ULONG)c[1] << 8) | c[2];
                    else
                        o[x] = (a << 24) | (((c[0] * a * 257 + 0x8080) >> 16) << 16) |
                               (((c[1] * a * 257 + 0x8080) >> 16) << 8) | ((c[2] * a * 257 + 0x8080) >> 16);
                }
            else
                for (x = 0; x < w; x++, c += 3)
                    o[x] = 0xFF000000 | ((ULONG)c[0] << 16) | ((ULONG)c[1] << 8) | c[2];
        }
        t = cur; cur = prev; prev = t;
    }
    ok = TRUE;
done:
    inflateEnd(&zs);
    FreeVec(cur);
    FreeVec(prev);
    return ok;
}

/* entpackte Pixel (vormultipliziert ARGB) oder NULL */
static const ULONG *smart_pixels(SmartSrc *s)
{
    unsigned char *rgba;
    int w, h, n;
    LONG k;
    if (s->px)
        return s->px;
    if (!s->enc)
        return NULL;
    if (dec_cache && dec_cache != s && dec_cache->enc && dec_cache->px) {
        FreeVec(dec_cache->px);         /* nur ein entpacktes Original zur Zeit */
        dec_cache->px = NULL;
    }
    if ((s->px = AllocVec(s->w * s->h * 4, MEMF_ANY)) && png_fast(s->enc, s->enclen, s->w, s->h, s->px)) {
        dec_cache = s;
        return s->px;
    }
    if (s->px) {
        FreeVec(s->px);
        s->px = NULL;
    }
    if (!(rgba = stbi_load_from_memory(s->enc, s->enclen, &w, &h, &n, 4)))
        return NULL;
    if (w != s->w || h != s->h || !(s->px = AllocVec(w * h * 4, MEMF_ANY))) {
        stbi_image_free(rgba);
        return NULL;
    }
    for (k = 0; k < w * h; k++) {
        const unsigned char *p = rgba + k * 4;
        ULONG a = p[3];
        s->px[k] = (a << 24) | (((p[0] * a * 257 + 0x8080) >> 16) << 16) |
                   (((p[1] * a * 257 + 0x8080) >> 16) << 8) | ((p[2] * a * 257 + 0x8080) >> 16);
    }
    stbi_image_free(rgba);
    dec_cache = s;
    return s->px;
}

/* ---- Rendern ---- */

typedef struct { const ULONG *px; LONG w, h; float m[6]; } Src;   /* m: Dokument -> Quelle */
static Src rs;

/* vormultipliziertes Pixel der Quelle, ausserhalb transparent */
static ULONG sp(LONG x, LONG y)
{
    return x >= 0 && y >= 0 && x < rs.w && y < rs.h ? rs.px[y * rs.w + x] : 0;
}

static ULONG lerp(ULONG a, ULONG b, ULONG f)
{
    ULONG g = 256 - f;
    ULONG rb = (((a & 0xFF00FF) * g + (b & 0xFF00FF) * f) >> 8) & 0xFF00FF;
    ULONG ag = (((a >> 8) & 0xFF00FF) * g + ((b >> 8) & 0xFF00FF) * f) & 0xFF00FF00;
    return rb | ag;
}

static ULONG unpre(ULONG p)
{
    ULONG a = p >> 24, r, g, b;
    if (!a || a == 255)
        return a ? p : 0;
    r = ((p >> 16) & 0xFF) * 255 / a;
    g = ((p >> 8) & 0xFF) * 255 / a;
    b = (p & 0xFF) * 255 / a;
    return (a << 24) | ((r > 255 ? 255 : r) << 16) | ((g > 255 ? 255 : g) << 8) | (b > 255 ? 255 : b);
}

/* Pixel (x, y) des Dokuments: Mittelpunkt abbilden, bilinear (gerade ARGB) */
static ULONG sample(LONG x, LONG y)
{
    float fx = x + 0.5f, fy = y + 0.5f;
    float u = rs.m[0] * fx + rs.m[1] * fy + rs.m[2] - 0.5f;
    float v = rs.m[3] * fx + rs.m[4] * fy + rs.m[5] - 0.5f;
    LONG iu, iv, du, dv;
    if (u < -1.0f || v < -1.0f || u >= rs.w || v >= rs.h)
        return 0;
    iu = (LONG)floorf(u);
    iv = (LONG)floorf(v);
    du = (LONG)((u - iu) * 256.0f);
    dv = (LONG)((v - iv) * 256.0f);
    return unpre(lerp(lerp(sp(iu, iv), sp(iu + 1, iv), du), lerp(sp(iu, iv + 1), sp(iu + 1, iv + 1), du), dv));
}

/* halbe Groesse (2x2 Mittel, vormultipliziert); Besitz beim Aufrufer */
static ULONG *half(const ULONG *s, LONG w, LONG h, LONG *nw, LONG *nh)
{
    LONG W = (w + 1) / 2, H = (h + 1) / 2, x, y;
    ULONG *d = AllocVec(W * H * 4, MEMF_ANY);
    if (!d)
        return NULL;
    for (y = 0; y < H; y++)
        for (x = 0; x < W; x++) {
            LONG x0 = x * 2, y0 = y * 2, x1 = x0 + 1 < w ? x0 + 1 : x0, y1 = y0 + 1 < h ? y0 + 1 : y0;
            ULONG a = s[y0 * w + x0], b = s[y0 * w + x1], c = s[y1 * w + x0], e = s[y1 * w + x1];
            ULONG rb = ((a & 0xFF00FF) + (b & 0xFF00FF) + (c & 0xFF00FF) + (e & 0xFF00FF) + 0x020002) >> 2;
            ULONG ag = (((a >> 8) & 0xFF00FF) + ((b >> 8) & 0xFF00FF) + ((c >> 8) & 0xFF00FF) +
                        ((e >> 8) & 0xFF00FF) + 0x020002) >> 2;
            d[y * W + x] = (rb & 0xFF00FF) | ((ag & 0xFF00FF) << 8);
        }
    *nw = W;
    *nh = H;
    return d;
}

static ULONG recip[256];        /* (255 << 16) / a */

/* Zeile x0..x1-1 bei y: Festkomma 16.16 schrittweise, innen ohne Randpruefung */
static void render_row(ULONG *o, LONG x0, LONG x1, LONG y)
{
    float fx = x0 + 0.5f, fy = y + 0.5f;
    LONG U = (LONG)floorf((rs.m[0] * fx + rs.m[1] * fy + rs.m[2] - 0.5f) * 65536.0f);
    LONG V = (LONG)floorf((rs.m[3] * fx + rs.m[4] * fy + rs.m[5] - 0.5f) * 65536.0f);
    LONG dU = (LONG)floorf(rs.m[0] * 65536.0f + 0.5f), dV = (LONG)floorf(rs.m[3] * 65536.0f + 0.5f);
    LONG w = rs.w, h = rs.h, x;
    const ULONG *px = rs.px;
    if (!recip[1]) {
        LONG a;
        for (a = 1; a < 256; a++)
            recip[a] = (255UL << 16) / a;
    }
    for (x = x0; x < x1; x++, U += dU, V += dV) {
        LONG iu = U >> 16, iv = V >> 16;
        ULONG fu = (U >> 8) & 0xFF, fv = (V >> 8) & 0xFF, p, a;
        if ((ULONG)iu < (ULONG)(w - 1) && (ULONG)iv < (ULONG)(h - 1)) {
            const ULONG *s = px + iv * w + iu;
            p = lerp(lerp(s[0], s[1], fu), lerp(s[w], s[w + 1], fu), fv);
        } else if (iu < -1 || iv < -1 || iu >= w || iv >= h) {
            o[x] = 0;
            continue;
        } else
            p = lerp(lerp(sp(iu, iv), sp(iu + 1, iv), fu), lerp(sp(iu, iv + 1), sp(iu + 1, iv + 1), fu), fv);
        a = p >> 24;
        if (a == 255 || !a)
            o[x] = a ? p : 0;
        else {
            ULONG r = (((p >> 16) & 0xFF) * recip[a] + 0x8000) >> 16;
            ULONG g = (((p >> 8) & 0xFF) * recip[a] + 0x8000) >> 16;
            ULONG b = ((p & 0xFF) * recip[a] + 0x8000) >> 16;
            o[x] = (a << 24) | ((r > 255 ? 255 : r) << 16) | ((g > 255 ? 255 : g) << 8) | (b > 255 ? 255 : b);
        }
    }
}

static ULONG ovf_sample(LONG x, LONG y)
{
    return sample(x, y);
}

/* Kacheln (und Ueberhang) der Ebene aus dem Original neu rechnen. u: Originale
 * der Kacheln und den alten Ueberhang ins Undo (NULL: verwerfen). FALSE ohne
 * Speicher bzw. ohne lesbares Original: dann bleibt die Ebene, wie sie war. */
BOOL smart_render(Doc *d, Layer *l, UndoRec *u)
{
    SmartSrc *s = l->smart;
    const ULONG *px;
    ULONG *mip = NULL;
    float *M = l->sm, det, cx[4], cy[4], step;
    LONG i, n = d->tw * d->th, bx0, by0, bx1, by1, tx, ty, y, mw, mh;
    Ovf *no;
    if (!s || !(px = smart_pixels(s)))
        return FALSE;
    det = M[0] * M[4] - M[1] * M[3];
    if (det > -1e-6f && det < 1e-6f)
        return FALSE;
    /* Umriss im Dokument */
    for (i = 0; i < 4; i++) {
        float u0 = (i & 1) ? (float)s->w : 0.0f, v0 = (i & 2) ? (float)s->h : 0.0f;
        cx[i] = M[0] * u0 + M[1] * v0 + M[2];
        cy[i] = M[3] * u0 + M[4] * v0 + M[5];
    }
    bx0 = bx1 = (LONG)floorf(cx[0]);
    by0 = by1 = (LONG)floorf(cy[0]);
    for (i = 0; i < 4; i++) {
        LONG a = (LONG)floorf(cx[i]), b = (LONG)floorf(cy[i]);
        if (a < bx0) bx0 = a;
        if (a > bx1) bx1 = a;
        if (b < by0) by0 = b;
        if (b > by1) by1 = b;
    }
    bx0--; by0--; bx1 += 2; by1 += 2;
    /* Dokument -> Quelle; beim Verkleinern erst auf eine passende Stufe halbieren */
    rs.px = px; rs.w = s->w; rs.h = s->h;
    rs.m[0] = M[4] / det;  rs.m[1] = -M[1] / det;
    rs.m[3] = -M[3] / det; rs.m[4] = M[0] / det;
    rs.m[2] = -(rs.m[0] * M[2] + rs.m[1] * M[5]);
    rs.m[5] = -(rs.m[3] * M[2] + rs.m[4] * M[5]);
    step = sqrtf(rs.m[0] * rs.m[0] + rs.m[3] * rs.m[3]);
    {
        float s2 = sqrtf(rs.m[1] * rs.m[1] + rs.m[4] * rs.m[4]);
        if (s2 > step)
            step = s2;
    }
    mw = s->w; mh = s->h;
    while (step > 2.0f && mw > 1 && mh > 1) {
        LONG nw, nh;
        ULONG *h2 = half(rs.px, mw, mh, &nw, &nh);
        if (!h2)
            break;
        if (mip)
            FreeVec(mip);
        mip = h2;
        rs.px = h2;
        for (i = 0; i < 6; i++)
            rs.m[i] *= (float)nw / mw;      /* Quelle halb so gross */
        mw = nw; mh = nh;
        rs.w = mw; rs.h = mh;
        step *= 0.5f;
    }
    /* Kacheln neu */
    for (i = 0; i < n; i++) {
        if (u)
            undo_add(u, i, l->tiles[i]);
        else if (l->tiles[i])
            FreeVec(l->tiles[i]);
        if (l->tiles[i] && d == doc)
            doc_mark_dirty(i % d->tw, i / d->tw);
        l->tiles[i] = NULL;
    }
    for (ty = 0; ty < d->th; ty++)
        for (tx = 0; tx < d->tw; tx++) {
            LONG x0 = tx << TILE_SHIFT, y0 = ty << TILE_SHIFT;
            LONG xa = x0 > bx0 ? x0 : bx0, xb = x0 + TILE_SIZE < bx1 ? x0 + TILE_SIZE : bx1;
            LONG ya = y0 > by0 ? y0 : by0, yb = y0 + TILE_SIZE < by1 ? y0 + TILE_SIZE : by1;
            Tile *t;
            if (xa >= xb || ya >= yb)
                continue;
            if (!(t = tile_new()))
                continue;
            for (y = ya; y < yb && y < d->h; y++)
                render_row(t->px + ((y - y0) << TILE_SHIFT) - x0, xa, xb < d->w ? xb : d->w, y);
            tile_update_flag(d, t, tx, ty);
            if (t->flag == TF_EMPTY)
                FreeVec(t);
            else {
                l->tiles[ty * d->tw + tx] = t;
                if (d == doc)
                    doc_mark_dirty(tx, ty);
            }
        }
    /* Ueberhang: was ausserhalb der Arbeitsflaeche liegt */
    no = ovf_build(bx0, by0, bx1, by1, d->w, d->h, ovf_sample);
    if (u) {
        u->has_ovf = TRUE;
        u->ovf = l->ovf;
    } else if (l->ovf)
        FreeVec(l->ovf);
    l->ovf = no;
    if (mip)
        FreeVec(mip);
    l->fx_valid = FALSE;
    return TRUE;
}

/* Verkettete Maske mitnehmen: neue Maske(p) = alte Maske(A^-1 p), bilinear. Eigener,
 * an den vorigen gehaengter Undo-Eintrag. Ausserhalb gilt der Ueberhang der Maske bzw.
 * ihre Grundfarbe; der neue Ueberhang wird nur bis zur Flaeche des Bildes behalten. */
static UBYTE *mt_img;
static Ovf *mt_ovf;
static ULONG mt_def;
static float mt_m[6];

static ULONG mt_get(LONG x, LONG y)
{
    if (x >= 0 && y >= 0 && x < doc->w && y < doc->h)
        return mt_img[y * doc->w + x];
    if (mt_ovf) {
        ULONG p = ovf_get(mt_ovf, x, y);
        if (p)
            return p & 0xFF;
    }
    return mt_def;
}

static ULONG mt_sample(LONG x, LONG y)
{
    float fx = x + 0.5f, fy = y + 0.5f;
    float u = mt_m[0] * fx + mt_m[1] * fy + mt_m[2] - 0.5f, v = mt_m[3] * fx + mt_m[4] * fy + mt_m[5] - 0.5f;
    LONG iu = (LONG)floorf(u), iv = (LONG)floorf(v);
    ULONG du = (ULONG)((u - iu) * 256.0f), dv = (ULONG)((v - iv) * 256.0f);
    ULONG a = (mt_get(iu, iv) * (256 - du) + mt_get(iu + 1, iv) * du) >> 8;
    ULONG b = (mt_get(iu, iv + 1) * (256 - du) + mt_get(iu + 1, iv + 1) * du) >> 8;
    return 0xFF000000 | (((a * (256 - dv) + b * dv) >> 8) * 0x010101);
}

/* Maske neu abbilden. inv: Ziel -> Quelle (affin, Dokumentkoordinaten) oder fn (beliebig,
 * Pixelmitte -> Quellpunkt; FALSE = ausserhalb, dort gilt die Grundfarbe). nearest:
 * naechster Nachbar (Spiegeln / 90-Grad-Drehen bleiben pixelgenau). */
void mask_remap(Layer *l, const float *inv, BOOL (*fn)(float x, float y, float *u, float *v),
                BOOL nearest, const char *name)
{
    LONG w = doc->w, h = doc->h, n = doc->tw * doc->th, i, x, y, tx, ty;
    Tile **nt;
    UndoRec *u;
    Ovf *no;
    if (!l->mask || l->mask_unlink)
        return;
    if (!(mt_img = AllocVec(w * h, MEMF_ANY)))
        return;
    if (!(nt = AllocVec(n * sizeof(Tile *), MEMF_ANY | MEMF_CLEAR))) {
        FreeVec(mt_img);
        return;
    }
    mt_def = l->mask_black ? 0 : 255;
    for (ty = 0; ty < doc->th; ty++)
        for (tx = 0; tx < doc->tw; tx++) {
            const Tile *t = mask_tile(l, ty * doc->tw + tx);
            LONG x0 = tx << TILE_SHIFT, y0 = ty << TILE_SHIFT;
            LONG vw = w - x0 < TILE_SIZE ? w - x0 : TILE_SIZE, vh = h - y0 < TILE_SIZE ? h - y0 : TILE_SIZE;
            for (y = 0; y < vh; y++) {
                UBYTE *d = mt_img + (y0 + y) * w + x0;
                if (!t)
                    memset(d, 255, vw);
                else {
                    const ULONG *sp2 = t->px + (y << TILE_SHIFT);
                    for (x = 0; x < vw; x++)
                        d[x] = (UBYTE)sp2[x];
                }
            }
        }
    mt_ovf = l->movf;
    if (inv)
        memcpy(mt_m, inv, sizeof(mt_m));
    else {
        mt_m[0] = mt_m[4] = 1.0f;
        mt_m[1] = mt_m[2] = mt_m[3] = mt_m[5] = 0.0f;
    }
    for (ty = 0; ty < doc->th; ty++)
        for (tx = 0; tx < doc->tw; tx++) {
            Tile *t = tile_new();
            if (!t)
                goto fail;
            for (y = 0; y < TILE_SIZE; y++) {
                LONG gy = (ty << TILE_SHIFT) + y;
                float fy = gy + 0.5f, fx = (tx << TILE_SHIFT) + 0.5f;
                LONG U = (LONG)floorf((mt_m[0] * fx + mt_m[1] * fy + mt_m[2] - 0.5f) * 65536.0f);
                LONG V = (LONG)floorf((mt_m[3] * fx + mt_m[4] * fy + mt_m[5] - 0.5f) * 65536.0f);
                LONG dU = (LONG)floorf(mt_m[0] * 65536.0f + 0.5f), dV = (LONG)floorf(mt_m[3] * 65536.0f + 0.5f);
                ULONG *o = t->px + (y << TILE_SHIFT);
                for (x = 0; x < TILE_SIZE; x++, U += dU, V += dV) {
                    LONG iu, iv;
                    ULONG fu, fv, a, b;
                    if (gy >= h || (tx << TILE_SHIFT) + x >= w) {
                        o[x] = 0xFF000000 | (mt_def * 0x010101);
                        continue;
                    }
                    if (fn) {
                        float fu2, fv2;
                        if (!fn((tx << TILE_SHIFT) + x + 0.5f, gy + 0.5f, &fu2, &fv2)) {
                            o[x] = 0xFF000000 | (mt_def * 0x010101);
                            continue;
                        }
                        U = (LONG)floorf((fu2 - 0.5f) * 65536.0f);
                        V = (LONG)floorf((fv2 - 0.5f) * 65536.0f);
                    }
                    if (nearest) {
                        o[x] = 0xFF000000 | (mt_get((U + 32768) >> 16, (V + 32768) >> 16) * 0x010101);
                        continue;
                    }
                    iu = U >> 16; iv = V >> 16;
                    fu = (U >> 8) & 0xFF; fv = (V >> 8) & 0xFF;
                    if ((ULONG)iu < (ULONG)(w - 1) && (ULONG)iv < (ULONG)(h - 1)) {
                        const UBYTE *s = mt_img + iv * w + iu;
                        a = (s[0] * (256 - fu) + s[1] * fu) >> 8;
                        b = (s[w] * (256 - fu) + s[w + 1] * fu) >> 8;
                    } else {
                        a = (mt_get(iu, iv) * (256 - fu) + mt_get(iu + 1, iv) * fu) >> 8;
                        b = (mt_get(iu, iv + 1) * (256 - fu) + mt_get(iu + 1, iv + 1) * fu) >> 8;
                    }
                    o[x] = 0xFF000000 | (((a * (256 - fv) + b * fv) >> 8) * 0x010101);
                }
            }
            tile_update_flag(doc, t, tx, ty);
            nt[ty * doc->tw + tx] = t;
        }
    /* Ueberhang der Maske: nur, wenn das Abgebildete nicht viel groesser als das Bild ist */
    no = NULL;
    if (!fn) {
        float A[6], det = mt_m[0] * mt_m[4] - mt_m[1] * mt_m[3];
        float cx[4], cy[4];
        LONG bx0, by0, bx1, by1, k;
        A[0] = mt_m[4] / det;  A[1] = -mt_m[1] / det;
        A[3] = -mt_m[3] / det; A[4] = mt_m[0] / det;
        A[2] = -(A[0] * mt_m[2] + A[1] * mt_m[5]);
        A[5] = -(A[3] * mt_m[2] + A[4] * mt_m[5]);
        for (k = 0; k < 4; k++) {
            float px0 = (k & 1) ? (float)w : 0.0f, py0 = (k & 2) ? (float)h : 0.0f;
            cx[k] = A[0] * px0 + A[1] * py0 + A[2];
            cy[k] = A[3] * px0 + A[4] * py0 + A[5];
        }
        bx0 = bx1 = (LONG)cx[0]; by0 = by1 = (LONG)cy[0];
        for (k = 1; k < 4; k++) {
            if ((LONG)cx[k] < bx0) bx0 = (LONG)cx[k];
            if ((LONG)cx[k] > bx1) bx1 = (LONG)cx[k];
            if ((LONG)cy[k] < by0) by0 = (LONG)cy[k];
            if ((LONG)cy[k] > by1) by1 = (LONG)cy[k];
        }
        if ((float)(bx1 - bx0) * (by1 - by0) <= 2.0f * w * h)
            no = ovf_build(bx0, by0, bx1 + 1, by1 + 1, w, h, mt_sample);
    }
    u = undo_begin(l, name);
    if (u) {
        u->on_mask = TRUE;
        u->chain = TRUE;        /* zusammen mit dem Smart-Objekt rueckgaengig */
        u->has_ovf = TRUE;
        u->ovf = l->movf;
    } else if (l->movf)
        FreeVec(l->movf);
    l->movf = no;
    for (i = 0; i < n; i++) {
        if (u)
            undo_add(u, i, l->mask[i]);
        else if (l->mask[i])
            FreeVec(l->mask[i]);
        l->mask[i] = nt[i];
        nt[i] = NULL;
    }
    undo_commit(u);
    mask_compact(doc, l);
fail:
    for (i = 0; i < n; i++)
        if (nt[i])
            FreeVec(nt[i]);
    FreeVec(nt);
    FreeVec(mt_img);
    mt_img = NULL;
}

/* Affine Abbildung A (Quelle -> Ziel) auf die verkettete Maske anwenden */
void mask_transform(Layer *l, const float *A, BOOL nearest, const char *name)
{
    float det = A[0] * A[4] - A[1] * A[3], m[6];
    if (det > -1e-6f && det < 1e-6f)
        return;
    m[0] = A[4] / det;  m[1] = -A[1] / det;
    m[3] = -A[3] / det; m[4] = A[0] / det;
    m[2] = -(m[0] * A[2] + m[1] * A[5]);
    m[5] = -(m[3] * A[2] + m[4] * A[5]);
    mask_remap(l, m, NULL, nearest, name);
}

/* Abbildung p -> (dx, dy) + L * (p - (sx, sy)) auf das Smart-Objekt anwenden und
 * neu rechnen, ein Undo-Schritt */
BOOL smart_transform(Layer *l, const float *L, float sx, float sy, float dx, float dy, const char *name)
{
    UndoRec *u;
    float M[6], old[6], *m = l->sm;
    ULONG t0;
    float det = L[0] * L[3] - L[1] * L[2];
    if (!l->smart || (det > -1e-6f && det < 1e-6f))
        return FALSE;
    M[0] = L[0] * m[0] + L[1] * m[3];
    M[1] = L[0] * m[1] + L[1] * m[4];
    M[3] = L[2] * m[0] + L[3] * m[3];
    M[4] = L[2] * m[1] + L[3] * m[4];
    M[2] = dx + L[0] * (m[2] - sx) + L[1] * (m[5] - sy);
    M[5] = dy + L[2] * (m[2] - sx) + L[3] * (m[5] - sy);
    u = undo_begin_struct(name);
    if (u)
        u->layer = l;
    t0 = now_us();
    memcpy(old, l->sm, sizeof(old));
    memcpy(l->sm, M, sizeof(M));
    if (!smart_render(doc, l, u)) {
        memcpy(l->sm, old, sizeof(old));
        undo_commit(u);         /* unveraendert: Eintrag verfaellt */
        status_message("Smart Object: not enough memory for the original");
        return FALSE;
    }
    undo_commit(u);
    smart_t_render = now_us() - t0;
    t0 = now_us();
    {
        float A[6];
        A[0] = L[0]; A[1] = L[1]; A[2] = dx - L[0] * sx - L[1] * sy;
        A[3] = L[2]; A[4] = L[3]; A[5] = dy - L[2] * sx - L[3] * sy;
        mask_transform(l, A, FALSE, name);
    }
    smart_t_mask = now_us() - t0;
    doc_mark_all_dirty();
    return TRUE;
}

/* Smart-Objekt zu normalen Pixeln (die Kacheln bleiben, wie sie sind) */
void smart_rasterize(Layer *l)
{
    UndoRec *u;
    if (!l || !l->smart)
        return;
    u = undo_begin_struct("Rasterize Smart Object");
    smart_set(l, NULL);
    undo_commit(u);
}

/* Pixelebene zum Smart-Objekt machen: Inhalt (samt Ueberhang) wird das Original */
BOOL smart_convert(Layer *l)
{
    LONG x0 = doc->w, y0 = doc->h, x1 = 0, y1 = 0, x, y, w, h;
    ULONG *px;
    SmartSrc *s;
    UndoRec *u;
    if (!l || l->kind != LK_PIXEL || l->text || l->smart)
        return FALSE;
    for (y = 0; y < doc->h; y++)
        for (x = 0; x < doc->w; x++)
            if (layer_get(l, x, y) >> 24) {
                if (x < x0) x0 = x;
                if (x >= x1) x1 = x + 1;
                if (y < y0) y0 = y;
                if (y >= y1) y1 = y + 1;
            }
    if (l->ovf) {
        Ovf *o = l->ovf;
        if (o->x < x0) x0 = o->x;
        if (o->y < y0) y0 = o->y;
        if (o->x + o->w > x1) x1 = o->x + o->w;
        if (o->y + o->h > y1) y1 = o->y + o->h;
    }
    if (x1 <= x0 || y1 <= y0) {
        status_message("Convert to Smart Object: the layer is empty");
        return FALSE;
    }
    w = x1 - x0;
    h = y1 - y0;
    if (!(px = AllocVec(w * h * 4, MEMF_ANY)) || !(s = smart_new(w, h, NULL, 0, px))) {
        if (px) FreeVec(px);
        status_message("Not enough memory");
        return FALSE;
    }
    for (y = 0; y < h; y++)
        for (x = 0; x < w; x++) {
            LONG gx = x0 + x, gy = y0 + y;
            ULONG p = gx >= 0 && gy >= 0 && gx < doc->w && gy < doc->h ? layer_get(l, gx, gy) :
                      l->ovf ? ovf_get(l->ovf, gx, gy) : 0, a = p >> 24;
            px[y * w + x] = (a << 24) | (((((p >> 16) & 0xFF) * a + 127) / 255) << 16) |
                            (((((p >> 8) & 0xFF) * a + 127) / 255) << 8) | (((p & 0xFF) * a + 127) / 255);
        }
    u = undo_begin_struct("Convert to Smart Object");
    smart_set(l, s);
    l->sm[0] = l->sm[4] = 1.0f;
    l->sm[1] = l->sm[3] = 0.0f;
    l->sm[2] = (float)x0;
    l->sm[5] = (float)y0;
    undo_commit(u);
    return TRUE;
}

/* Original als vormultiplizierte Pixel (zum Speichern ohne Datei); NULL ohne Speicher */
const ULONG *smart_get_pixels(SmartSrc *s)
{
    return smart_pixels(s);
}
