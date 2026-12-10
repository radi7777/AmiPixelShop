/*
 * psd.c - Photoshop-Dateien (.psd) mit Ebenen laden
 *
 * Unterstuetzt: RGB und Graustufen, 8 Bit, unkomprimiert oder RLE (PackBits).
 * Uebernommen werden Ebenen mit Name (Unicode), Deckkraft, Fill, Sichtbarkeit,
 * Fuellmethode, Schnittmaske, Ebenenmaske und Gruppen (auch Pass Through).
 * Ebenenstile aus lfx2/lmfx (Deskriptor): alle Effekte, die AmiPixelShop kennt.
 * Fuellebenen Volltonfarbe/Verlauf ohne Vektormaske werden editierbare Fuellebenen;
 * Formebenen (mit Vektormaske) und Musterfuellungen kommen als Pixel.
 * Pixel ausserhalb der Flaeche landen im Ueberhang der Ebene.
 * Text- und Smart-Objekt-Ebenen kommen als Pixel. Korrekturebenen Levels (auch je
 * Kanal), Curves, Exposure, Vibrance, Hue/Saturation, Brightness/Contrast, Color
 * Balance, Black & White, Photo Filter, Channel Mixer, Selective Color, Gradient Map
 * (erster/letzter Farbstopp), Invert, Threshold und Posterize werden uebernommen,
 * andere als ausgeblendete leere Ebene angelegt. Einfache
 * Ebenenstile (lrFX: Schlagschatten, Schein nach aussen) kommen mit.
 * Kanaele: RAW, RLE, ZIP (mit und ohne Vorhersage). Ohne Ebenenteil (oder bei anderen
 * Formaten) liefert load_psd NULL mit leerem err: dann laedt stb_image das
 * zusammengesetzte Bild.
 * Die Datei wird gepuffert gelesen (nicht ganz in den Speicher: PSDs werden
 * schnell 100 MB gross).
 */
#include <exec/types.h>
#include <exec/memory.h>
#include <dos/dos.h>
#include <proto/exec.h>
#include <proto/dos.h>
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <math.h>
#include "apx.h"

extern char *stbi_zlib_decode_malloc_guesssize(const char *buffer, int len, int initial_size, int *outlen);

#define RD_BUF 65536

typedef struct {
    BPTR fh;
    LONG pos, len, idx;         /* Dateilage von buf[0], gueltige Bytes, Lesestelle */
    BOOL bad;
    UBYTE buf[RD_BUF];
} Rd;

static LONG tell(Rd *r) { return r->pos + r->idx; }

static BOOL refill(Rd *r)
{
    r->pos += r->len;
    r->idx = 0;
    r->len = Read(r->fh, r->buf, RD_BUF);
    if (r->len <= 0) {
        r->len = 0;
        r->bad = TRUE;
        return FALSE;
    }
    return TRUE;
}

static void seek_to(Rd *r, LONG at)
{
    if (at >= r->pos && at <= r->pos + r->len) {
        r->idx = at - r->pos;
        return;
    }
    if (Seek(r->fh, at, OFFSET_BEGINNING) < 0)
        r->bad = TRUE;
    r->pos = at;
    r->len = r->idx = 0;
}

static void skip(Rd *r, ULONG n) { seek_to(r, tell(r) + (LONG)n); }

static ULONG u8(Rd *r)
{
    if (r->idx >= r->len && !refill(r))
        return 0;
    return r->buf[r->idx++];
}
static ULONG u16(Rd *r) { ULONG v = u8(r) << 8; return v | u8(r); }
static ULONG u32(Rd *r) { ULONG v = u16(r) << 16; return v | u16(r); }

static BOOL rd_bytes(Rd *r, UBYTE *dst, LONG n)
{
    while (n > 0) {
        LONG k;
        if (r->idx >= r->len && !refill(r))
            return FALSE;
        k = r->len - r->idx;
        if (k > n)
            k = n;
        CopyMem(r->buf + r->idx, dst, k);
        r->idx += k;
        dst += k;
        n -= k;
    }
    return TRUE;
}

#define K(a, b, c, d) (((ULONG)(a) << 24) | ((ULONG)(b) << 16) | ((ULONG)(c) << 8) | (ULONG)(d))

static const struct { ULONG key; UBYTE mode; } bmap[] = {
    { K('n','o','r','m'), BM_NORMAL }, { K('d','i','s','s'), BM_NORMAL },
    { K('d','a','r','k'), BM_DARKEN }, { K('m','u','l',' '), BM_MULTIPLY },
    { K('i','d','i','v'), BM_COLORBURN }, { K('l','b','r','n'), BM_LINEARBURN },
    { K('d','k','C','l'), BM_DARKEN }, { K('l','i','t','e'), BM_LIGHTEN },
    { K('s','c','r','n'), BM_SCREEN }, { K('d','i','v',' '), BM_COLORDODGE },
    { K('l','d','d','g'), BM_LINEARDODGE }, { K('l','g','C','l'), BM_LIGHTEN },
    { K('o','v','e','r'), BM_OVERLAY }, { K('s','L','i','t'), BM_SOFTLIGHT },
    { K('h','L','i','t'), BM_HARDLIGHT }, { K('v','L','i','t'), BM_VIVIDLIGHT },
    { K('l','L','i','t'), BM_LINEARLIGHT }, { K('p','L','i','t'), BM_PINLIGHT },
    { K('h','M','i','x'), BM_HARDMIX }, { K('d','i','f','f'), BM_DIFFERENCE },
    { K('s','m','u','d'), BM_EXCLUSION }, { K('f','s','u','b'), BM_SUBTRACT },
    { K('f','d','i','v'), BM_DIVIDE }, { K('h','u','e',' '), BM_HUE },
    { K('s','a','t',' '), BM_SATURATION }, { K('c','o','l','r'), BM_COLOR },
    { K('l','u','m',' '), BM_LUMINOSITY },
};

static UBYTE blend_mode(ULONG key)
{
    LONG i;
    for (i = 0; i < (LONG)(sizeof(bmap) / sizeof(bmap[0])); i++)
        if (bmap[i].key == key)
            return bmap[i].mode;
    return BM_NORMAL;
}

/* ein Kanal (w x h) nach out (Abstand step Bytes); row: Puffer >= 2*w+16;
 * clen: Laenge der Kanaldaten samt Kompressionskennung */
static BOOL read_channel(Rd *r, LONG w, LONG h, UBYTE *out, LONG step, UBYTE *row, ULONG clen)
{
    ULONG comp = u16(r);
    LONG y, x;
    if (w <= 0 || h <= 0)
        return !r->bad;
    if (comp == 2 || comp == 3) {
        /* ZIP (zlib), 3 = mit Vorhersage: jedes Byte als Differenz zum linken */
        char *src, *raw;
        int rawlen = 0;
        if (clen < 3 || !(src = AllocVec(clen - 2, MEMF_ANY)))
            return FALSE;
        if (!rd_bytes(r, (UBYTE *)src, clen - 2)) {
            FreeVec(src);
            return FALSE;
        }
        raw = stbi_zlib_decode_malloc_guesssize(src, clen - 2, w * h, &rawlen);
        FreeVec(src);
        if (!raw || rawlen < w * h) {
            if (raw) free(raw);
            return FALSE;
        }
        for (y = 0; y < h; y++) {
            UBYTE *ln = (UBYTE *)raw + y * w, *o = out + y * w * step;
            if (comp == 3)
                for (x = 1; x < w; x++)
                    ln[x] += ln[x - 1];
            for (x = 0; x < w; x++)
                o[x * step] = ln[x];
        }
        free(raw);
        return TRUE;
    }
    if (comp == 0) {
        for (y = 0; y < h; y++) {
            UBYTE *o = out + y * w * step;
            if (!rd_bytes(r, row, w))
                return FALSE;
            for (x = 0; x < w; x++)
                o[x * step] = row[x];
        }
        return TRUE;
    }
    if (comp == 1) {
        UWORD *cnt = AllocVec(h * 2, MEMF_ANY);
        BOOL ok = TRUE;
        if (!cnt || !rd_bytes(r, (UBYTE *)cnt, h * 2)) {
            if (cnt)
                FreeVec(cnt);
            return FALSE;
        }
        for (y = 0; y < h && ok; y++) {
            LONG len = cnt[y];      /* Big-Endian wie der 68k */
            const UBYTE *s = row, *e = row + len;
            UBYTE *o = out + y * w * step;
            if (len > 2 * w + 16 || !rd_bytes(r, row, len)) {
                ok = FALSE;
                break;
            }
            x = 0;
            /* laufender Zeiger statt x * step je Byte; Laengen vorab begrenzen */
            while (s < e && x < w) {
                LONG c = (BYTE)*s++;
                if (c >= 0) {
                    c++;
                    if (c > e - s) c = e - s;
                    if (c > w - x) c = w - x;
                    x += c;
                    if (step == 4)
                        for (; c > 0; c--, o += 4)
                            *o = *s++;
                    else
                        for (; c > 0; c--, o += step)
                            *o = *s++;
                } else if (c != -128) {
                    UBYTE v = s < e ? *s++ : 0;
                    c = 1 - c;
                    if (c > w - x) c = w - x;
                    x += c;
                    if (step == 4)
                        for (; c > 0; c--, o += 4)
                            *o = v;
                    else
                        for (; c > 0; c--, o += step)
                            *o = v;
                }
            }
        }
        FreeVec(cnt);
        return ok;
    }
    return FALSE;               /* ZIP: nicht unterstuetzt */
}

/* UTF-16BE -> UTF-8 (nur bis U+07FF, sonst '?') */
static void utf16_name(Rd *r, char *dst, LONG max)
{
    ULONG n = u32(r), i;
    LONG k = 0;
    for (i = 0; i < n && !r->bad; i++) {
        ULONG c = u16(r);
        if (!c)
            continue;
        if (c < 0x80) {
            if (k + 1 < max) dst[k++] = (char)c;
        } else if (c < 0x800) {
            if (k + 2 < max) {
                dst[k++] = (char)(0xC0 | (c >> 6));
                dst[k++] = (char)(0x80 | (c & 0x3F));
            }
        } else if (k + 1 < max)
            dst[k++] = '?';
    }
    dst[k] = 0;
}

typedef struct {
    LONG top, left, bottom, right, nch;
    WORD chid[32];
    ULONG chlen[32];
    ULONG bkey;
    UBYTE opacity, clip, flags, fill;
    LONG section;               /* lsct: 0 normal, 1/2 Gruppe offen/zu, 3 Gruppenende */
    BOOL pass, adjust;
    LONG mtop, mleft, mbottom, mright;
    UBYTE mdef, mflags;
    BOOL hasmask;
    char name[32];
    LONG adj_cmd;               /* uebernommene Korrektur (CMD_ADJ_*) oder 0 */
    LONG adj_v[6];
    LayerFx fx;
    BOOL has_fx;
    BOOL fx2;                   /* Effekte aus lfx2/lmfx (ersetzen lrFX) */
    LONG fill_cmd;              /* Fuellebene: CMD_FILL_SOLID/GRAD, Werte in adj_v */
    BOOL vmask;                 /* Vektormaske (Formebene) */
    BOOL full;                  /* Korrektur vollstaendig in ax (statt adj_v) */
    Layer *lay;                 /* angelegte Ebene */
    char suid[64];              /* Smart-Objekt (PlLd): Kennung des Originals */
    float sq[8];                /* Ecken des Originals im Dokument: oben links, oben rechts, unten rechts, unten links */
    BOOL plcd;                  /* PlLd gelesen, affin und ohne Verkruemmung */
    AdjInfo ax;
    BOOL pattern;               /* Musterfuellung */
} Rec;

/* Farbe aus 2 Byte Farbraum + 4 x 2 Byte (16 Bit je Kanal) */
static ULONG rd_color(Rd *r)
{
    ULONG c0, c1, c2;
    u16(r);
    c0 = u16(r) >> 8;
    c1 = u16(r) >> 8;
    c2 = u16(r) >> 8;
    u16(r);
    return (c0 << 16) | (c1 << 8) | c2;
}

/* Prozent: aeltere Dateien 0..100, manche 0..255 */
static LONG pct(ULONG v)
{
    return v > 100 ? (LONG)(v * 100 / 255) : (LONG)v;
}

/* Wert in Pixeln: ganzzahlig oder 16.16-Festkomma */
static LONG px16(ULONG v)
{
    return v > 0xFFFF ? (LONG)(v >> 16) : (LONG)v;
}

/* einfache Ebeneneffekte (lrFX): Schlagschatten und Schein nach aussen */
static void read_lrfx(Rd *r, Rec *rc, LONG end)
{
    LONG n, i;
    u16(r);                     /* Version */
    n = u16(r);
    for (i = 0; i < n && tell(r) + 12 <= end && !r->bad; i++) {
        ULONG sig = u32(r), key = u32(r), size = u32(r);
        LONG nx = tell(r) + size;
        if (sig != K('8','B','I','M'))
            break;
        if (key == K('d','s','d','w') && size >= 41) {
            LONG blur, angle, dist, on, op;
            ULONG col;
            u32(r);             /* Version */
            blur = px16(u32(r));
            u32(r);             /* Intensitaet */
            angle = (LONG)u32(r);
            dist = px16(u32(r));
            col = rd_color(r);
            u32(r); u32(r);     /* Fuellmethode */
            on = u8(r);
            u8(r);
            op = pct(u8(r));
            rc->fx.sh_on = on != 0;
            rc->fx.sh_opacity = op;
            rc->fx.sh_angle = angle;
            rc->fx.sh_dist = dist;
            rc->fx.sh_size = blur;
            rc->fx.sh_color = col;
            rc->has_fx |= on != 0;
        } else if (key == K('o','g','l','w') && size >= 32) {
            LONG blur, on, op;
            ULONG col;
            u32(r);
            blur = px16(u32(r));
            u32(r);             /* Intensitaet */
            col = rd_color(r);
            u32(r); u32(r);
            on = u8(r);
            op = pct(u8(r));
            rc->fx.gl_on = on != 0;
            rc->fx.gl_opacity = op;
            rc->fx.gl_size = blur;
            rc->fx.gl_color = col;
            rc->has_fx |= on != 0;
        }
        seek_to(r, nx);
    }
}

/* ---------- Photoshop-Deskriptoren (lfx2, lmfx, SoCo, GdFl) ----------
 * Werte werden mit ihrem Pfad (Schluessel der umgebenden Objekte, je die ersten
 * 4 Zeichen) an eine Rueckruffunktion gegeben. */
#define DMAX 8
typedef struct {
    ULONG path[DMAX];           /* Schluessel der Ebenen */
    LONG li[DMAX];              /* Listenindex je Ebene (-1: kein Listenelement) */
    LONG depth;
    void (*fn)(void *ctx, const ULONG *path, const LONG *li, LONG depth, ULONG key, double v, ULONG e);
    void *ctx;
} Desc;

static LONG psd_angle = 120;   /* globales Licht (Ressource 1037) */

static ULONG d_key(Rd *r)
{
    ULONG n = u32(r), k = 0, i;
    if (!n)
        return u32(r);
    for (i = 0; i < n; i++) {
        ULONG c = u8(r);
        if (i < 4)
            k |= c << (24 - 8 * i);
    }
    for (; i < 4; i++)
        k |= (ULONG)' ' << (24 - 8 * i);
    return k;
}

static double d_double(Rd *r)
{
    union { UBYTE b[8]; double d; } u;
    rd_bytes(r, u.b, 8);        /* Big-Endian wie der 68k */
    return u.d;
}

static BOOL d_object(Rd *r, Desc *ds);

static BOOL d_value(Rd *r, Desc *ds, ULONG key, ULONG type)
{
    if (r->bad || ds->depth >= DMAX - 1)
        return FALSE;
    switch (type) {
    case K('O','b','j','c'): case K('G','l','b','O'): {
        BOOL ok;
        ds->path[ds->depth] = key;
        ds->depth++;
        ds->li[ds->depth] = -1;
        skip(r, u32(r) * 2);    /* Name */
        d_key(r);               /* Klasse */
        ok = d_object(r, ds);
        ds->depth--;
        return ok; }
    case K('V','l','L','s'): {
        ULONG n = u32(r), i;
        for (i = 0; i < n && !r->bad; i++) {
            ULONG t = u32(r);
            ds->li[ds->depth] = i;
            if (!d_value(r, ds, key, t))
                return FALSE;
        }
        ds->li[ds->depth] = -1;
        return TRUE; }
    case K('d','o','u','b'):
        ds->fn(ds->ctx, ds->path, ds->li, ds->depth, key, d_double(r), 0);
        return TRUE;
    case K('U','n','t','F'):
        u32(r);
        ds->fn(ds->ctx, ds->path, ds->li, ds->depth, key, d_double(r), 0);
        return TRUE;
    case K('U','n','F','l'): {
        ULONG n;
        u32(r);
        n = u32(r);
        skip(r, n * 8);
        return TRUE; }
    case K('l','o','n','g'):
        ds->fn(ds->ctx, ds->path, ds->li, ds->depth, key, (double)(LONG)u32(r), 0);
        return TRUE;
    case K('c','o','m','p'):
        skip(r, 8);
        return TRUE;
    case K('b','o','o','l'):
        ds->fn(ds->ctx, ds->path, ds->li, ds->depth, key, (double)u8(r), 0);
        return TRUE;
    case K('e','n','u','m'): {
        ULONG e;
        d_key(r);
        e = d_key(r);
        ds->fn(ds->ctx, ds->path, ds->li, ds->depth, key, 0.0, e);
        return TRUE; }
    case K('T','E','X','T'):
        skip(r, u32(r) * 2);
        return TRUE;
    case K('t','y','p','e'): case K('G','l','b','C'):
        skip(r, u32(r) * 2);
        d_key(r);
        return TRUE;
    case K('t','d','t','a'): case K('a','l','i','s'): case K('P','t','h',' '):
        skip(r, u32(r));
        return TRUE;
    case K('o','b','j',' '): {
        ULONG n = u32(r), i;
        for (i = 0; i < n && !r->bad; i++) {
            ULONG t = u32(r);
            if (t == K('p','r','o','p')) { skip(r, u32(r) * 2); d_key(r); d_key(r); }
            else if (t == K('C','l','s','s')) { skip(r, u32(r) * 2); d_key(r); }
            else if (t == K('E','n','m','r')) { skip(r, u32(r) * 2); d_key(r); d_key(r); d_key(r); }
            else if (t == K('r','e','l','e')) { skip(r, u32(r) * 2); d_key(r); u32(r); }
            else if (t == K('I','d','n','t') || t == K('i','n','d','x')) u32(r);
            else if (t == K('n','a','m','e')) { skip(r, u32(r) * 2); d_key(r); skip(r, u32(r) * 2); }
            else return FALSE;
        }
        return TRUE; }
    }
    return FALSE;               /* unbekannter Typ: Rest nicht lesbar */
}

static BOOL d_object(Rd *r, Desc *ds)
{
    ULONG n = u32(r), i;
    for (i = 0; i < n && !r->bad; i++) {
        ULONG key = d_key(r), type = u32(r);
        if (!d_value(r, ds, key, type))
            return FALSE;
    }
    return !r->bad;
}

/* Deskriptor ab der aktuellen Stelle (Version 16 schon gelesen) */
static void d_parse(Rd *r, void (*fn)(void *, const ULONG *, const LONG *, LONG, ULONG, double, ULONG), void *ctx)
{
    Desc ds;
    memset(&ds, 0, sizeof(ds));
    ds.fn = fn;
    ds.ctx = ctx;
    ds.li[0] = -1;
    skip(r, u32(r) * 2);
    d_key(r);
    d_object(r, &ds);
}

static LONG d_round(double v) { return (LONG)(v < 0 ? v - 0.5 : v + 0.5); }

/* Farbe aus Rd/Grn/Bl in *c einsetzen */
static void d_color(ULONG *c, ULONG key, double v)
{
    LONG x = d_round(v), sh;
    if (key == K('R','d',' ',' ')) sh = 16;
    else if (key == K('G','r','n',' ')) sh = 8;
    else if (key == K('B','l',' ',' ')) sh = 0;
    else return;
    x = x < 0 ? 0 : x > 255 ? 255 : x;
    *c = (*c & ~(0xFFUL << sh)) | ((ULONG)x << sh);
}

/* Wert i eines Reglersatzes (0..5 in v, danach in x) */
static LONG *av(AdjInfo *a, LONG i) { return i < 6 ? &a->v[i] : &a->x[i - 6]; }

static float rd_float(Rd *r)
{
    union { ULONG u; float f; } c;
    c.u = u32(r);
    return c.f;
}

static LONG clamp255(float v) { return v < 0.0f ? 0 : v > 255.0f ? 255 : (LONG)(v + 0.5f); }

/* linear -> sRGB, 0..1 */
static float lin2s(float c)
{
    if (c <= 0.0031308f)
        return 12.92f * c;
    return 1.055f * powf(c, 1.0f / 2.4f) - 0.055f;
}

/* XYZ (D50 wie Photoshop, 0..1) -> sRGB */
static ULONG xyz_rgb(float X, float Y, float Z)
{
    /* Bradford D50 -> sRGB (D65) */
    float r = 3.1338561f * X - 1.6168667f * Y - 0.4906146f * Z;
    float g = -0.9787684f * X + 1.9161415f * Y + 0.0334540f * Z;
    float b = 0.0719453f * X - 0.2289914f * Y + 1.4052427f * Z;
    return (clamp255(lin2s(r < 0 ? 0 : r) * 255.0f) << 16) | (clamp255(lin2s(g < 0 ? 0 : g) * 255.0f) << 8) |
           clamp255(lin2s(b < 0 ? 0 : b) * 255.0f);
}

static float lab_f(float t) { return t > 0.206893f ? t * t * t : (t - 16.0f / 116.0f) / 7.787f; }

static ULONG lab_rgb(float L, float A, float B)
{
    float fy = (L + 16.0f) / 116.0f;
    return xyz_rgb(0.9642f * lab_f(fy + A / 500.0f), lab_f(fy), 0.8249f * lab_f(fy - B / 200.0f));
}

/* Photoshop-Farbe: Farbraum + 4 Werte (16 Bit) */
static ULONG rd_pscolor(Rd *r)
{
    ULONG sp = u16(r), c[4], k;
    for (k = 0; k < 4; k++)
        c[k] = u16(r);
    if (sp == 7)                /* Lab: L 0..10000, a/b -12800..12700 */
        return lab_rgb(c[0] / 100.0f, (WORD)c[1] / 100.0f, (WORD)c[2] / 100.0f);
    if (sp == 8)                /* Graustufen 0..10000 */
        return 0x010101 * (ULONG)clamp255(255.0f - c[0] * 255.0f / 10000.0f);
    return ((c[0] >> 8) << 16) | ((c[1] >> 8) << 8) | (c[2] >> 8);     /* RGB */
}

/* Vibrance (vibA), Black & White (blwh): Deskriptorwerte */
static void adj_item(void *ctx, const ULONG *path, const LONG *li, LONG depth, ULONG key, double v, ULONG e)
{
    Rec *rc = ctx;
    AdjInfo *a = &rc->ax;
    LONG iv = d_round(v);
    if (a->cmd == CMD_ADJ_VIBRANCE && depth == 0) {
        if (key == K('v','i','b','r')) a->v[0] = iv;
        else if (key == K('S','t','r','t')) a->v[1] = iv;
    } else if (a->cmd == CMD_ADJ_BW) {
        static const ULONG ks[6] = { K('R','d',' ',' '), K('Y','l','l','w'), K('G','r','n',' '),
                                     K('C','y','n',' '), K('B','l',' ',' '), K('M','g','n','t') };
        LONG k;
        if (depth == 0) {
            for (k = 0; k < 6; k++)
                if (key == ks[k])
                    a->v[k] = iv;
            if (key == K('u','s','e','T'))
                *av(a, 6) = iv != 0;
        } else if (depth == 1 && path[0] == K('t','i','n','t'))
            d_color((ULONG *)&a->x[10], key, v);    /* Tonfarbe zwischenspeichern */
    }
    (void)li; (void)e;
}

/* RGB -> Farbton (Grad) und Saettigung (%), HSV */
static void rgb_hs(ULONG c, LONG *h, LONG *s)
{
    LONG r = (c >> 16) & 255, g = (c >> 8) & 255, b = c & 255;
    LONG mx = r > g ? (r > b ? r : b) : (g > b ? g : b), mn = r < g ? (r < b ? r : b) : (g < b ? g : b), d = mx - mn;
    float hh = 0.0f;
    *s = mx ? d * 100 / mx : 0;
    if (d) {
        if (mx == r) hh = 60.0f * (g - b) / d;
        else if (mx == g) hh = 60.0f * (b - r) / d + 120.0f;
        else hh = 60.0f * (r - g) / d + 240.0f;
    }
    if (hh < 0.0f) hh += 360.0f;
    *h = (LONG)(hh + 0.5f) % 360;
}

/* Ebenenstil (lfx2, lmfx): Effekt -> Felder von LayerFx */
static void fx_item(void *ctx, const ULONG *path, const LONG *li, LONG depth, ULONG key, double v, ULONG e)
{
    Rec *rc = ctx;
    LayerFx *f = &rc->fx;
    ULONG fxk;
    LONG iv = d_round(v);
    BOOL glob = FALSE;
    if (depth == 0) {
        if (key == K('m','a','s','t'))      /* masterFXSwitch */
            f->hidden = !iv;
        return;
    }
    if (li[0] > 0)
        return;                 /* mehrere gleiche Effekte (lmfx): nur der erste */
    fxk = path[0];
    if (depth >= 2 && path[1] == K('C','l','r',' ')) {
        ULONG *c = NULL;
        if (fxk == K('D','r','S','h') || fxk == K('d','r','o','p')) c = &f->sh_color;
        else if (fxk == K('I','r','S','h') || fxk == K('i','n','n','e')) c = &f->is_color;
        else if (fxk == K('O','r','G','l')) c = &f->gl_color;
        else if (fxk == K('I','r','G','l')) c = &f->ig_color;
        else if (fxk == K('C','h','F','X')) c = &f->sa_color;
        else if (fxk == K('S','o','F','i') || fxk == K('s','o','l','i')) c = &f->co_color;
        else if (fxk == K('F','r','F','X') || fxk == K('f','r','a','m')) c = &f->st_color;
        if (c)
            d_color(c, key, v);
        return;
    }
    if ((fxk == K('G','r','F','l') || fxk == K('g','r','a','d')) && depth >= 3 && path[1] == K('G','r','a','d')) {
        /* Verlauf: Farbstopps; erster -> Start, letzter -> Ende */
        if (path[2] == K('C','l','r','s') && depth >= 4 && path[3] == K('C','l','r',' '))
            d_color(li[2] == 0 ? &f->go_c0 : &f->go_c1, key, v);
        return;
    }
    if (depth != 1)
        return;
    if (key == K('u','g','l','g'))
        glob = iv != 0;
#define FXSET(on_, op_, ang_, dist_, size_) \
    if (key == K('e','n','a','b')) { on_ = iv != 0; rc->has_fx |= iv != 0; } \
    else if (key == K('O','p','c','t')) op_ = iv; \
    else if (key == K('l','a','g','l')) ang_ = iv; \
    else if (key == K('D','s','t','n')) dist_ = iv; \
    else if (key == K('b','l','u','r')) size_ = iv; \
    else if (glob) ang_ = psd_angle;
    {
        LONG dummy = 0;
        if (fxk == K('D','r','S','h') || fxk == K('d','r','o','p')) { FXSET(f->sh_on, f->sh_opacity, f->sh_angle, f->sh_dist, f->sh_size) }
        else if (fxk == K('I','r','S','h') || fxk == K('i','n','n','e')) { FXSET(f->is_on, f->is_opacity, f->is_angle, f->is_dist, f->is_size) }
        else if (fxk == K('O','r','G','l')) { FXSET(f->gl_on, f->gl_opacity, dummy, dummy, f->gl_size) }
        else if (fxk == K('I','r','G','l')) { FXSET(f->ig_on, f->ig_opacity, dummy, dummy, f->ig_size) }
        else if (fxk == K('C','h','F','X')) { FXSET(f->sa_on, f->sa_opacity, f->sa_angle, f->sa_dist, f->sa_size) }
        else if (fxk == K('S','o','F','i') || fxk == K('s','o','l','i')) { FXSET(f->co_on, f->co_opacity, dummy, dummy, dummy) }
        else if (fxk == K('F','r','F','X') || fxk == K('f','r','a','m')) {
            FXSET(f->st_on, f->st_opacity, dummy, dummy, dummy)
            else if (key == K('S','z',' ',' ')) f->st_size = iv;
        } else if (fxk == K('G','r','F','l') || fxk == K('g','r','a','d')) {
            FXSET(f->go_on, f->go_opacity, dummy, dummy, dummy)
            else if (key == K('A','n','g','l')) f->go_angle = iv;
            else if (key == K('R','v','r','s')) f->go_reverse = iv != 0;
            else if (key == K('A','l','g','n')) f->go_align = iv != 0;
        } else if (fxk == K('e','b','b','l')) {
            FXSET(f->bv_on, dummy, f->bv_angle, dummy, f->bv_size)
            else if (key == K('h','g','l','O')) f->bv_hi_op = iv;
            else if (key == K('s','d','w','O')) f->bv_sh_op = iv;
            else if (key == K('s','r','g','R')) f->bv_depth = iv;
        }
        (void)dummy;
    }
#undef FXSET
    (void)e;
}

/* Fuellebene SoCo / GdFl -> Werte wie CMD_FILL_SOLID / CMD_FILL_GRAD */
static void fill_item(void *ctx, const ULONG *path, const LONG *li, LONG depth, ULONG key, double v, ULONG e)
{
    Rec *rc = ctx;
    if (depth >= 1 && path[depth - 1] == K('C','l','r',' ')) {
        if (rc->fill_cmd == CMD_FILL_SOLID)
            d_color((ULONG *)&rc->adj_v[0], key, v);
        else if (depth >= 3 && path[0] == K('G','r','a','d') && path[1] == K('C','l','r','s'))
            d_color((ULONG *)&rc->adj_v[li[1] == 0 ? 0 : 1], key, v);
        return;
    }
    if (depth != 0 || rc->fill_cmd != CMD_FILL_GRAD)
        return;
    if (key == K('A','n','g','l'))
        rc->adj_v[2] = d_round(v);
    else if (key == K('S','c','l',' '))
        rc->adj_v[3] = d_round(v);
    else if (key == K('T','y','p','e'))
        rc->adj_v[4] = e == K('R','d','l',' ');
    else if (key == K('R','v','r','s'))
        rc->adj_v[5] = d_round(v) != 0;
}

/* Pixel einer Ebene (Rechteck) auf Kacheln und Ueberhang verteilen */
static const ULONG *pk_buf;
static LONG pk_x, pk_y, pk_w, pk_h;

static ULONG pk_get(LONG x, LONG y)
{
    x -= pk_x;
    y -= pk_y;
    return x >= 0 && y >= 0 && x < pk_w && y < pk_h ? pk_buf[y * pk_w + x] : 0;
}

ULONG psd_t[4];                 /* Messung (CONVERT): Kanaele, Verteilen, Ueberhang, Maske */
LONG psd_check;                 /* Test: 1 = Ueberhang doppelt bauen und vergleichen, 2 = Abweichung */

static BOOL put_pixels(Doc *d, Layer *l, const ULONG *buf, LONG x0, LONG y0, LONG w, LONG h)
{
    LONG x, y;
    ULONG t0 = now_us();
    /* zeilenweise je Kachel-Spanne; Kachel nur anlegen, wenn die Spanne Deckendes hat,
     * durchsichtige Pixel bleiben 0 (wie zuvor pixelweise) */
    for (y = y0 < 0 ? 0 : y0; y < y0 + h && y < d->h; y++) {
        LONG xe = x0 + w < d->w ? x0 + w : d->w;
        const ULONG *src = buf + (y - y0) * w - x0;
        for (x = x0 < 0 ? 0 : x0; x < xe; ) {
            LONG idx = (y >> TILE_SHIFT) * d->tw + (x >> TILE_SHIFT);
            LONG se = ((x >> TILE_SHIFT) + 1) << TILE_SHIFT, k;
            ULONG *dp;
            if (se > xe)
                se = xe;
            if (!l->tiles[idx]) {
                for (k = x; k < se && !(src[k] >> 24); k++)
                    ;
                if (k == se) {
                    x = se;
                    continue;
                }
                if (!(l->tiles[idx] = tile_new()))
                    return FALSE;
            }
            dp = l->tiles[idx]->px + ((y & TILE_MASK) << TILE_SHIFT) - (x & ~TILE_MASK);
            for (k = x; k < se; k++) {
                ULONG v = src[k];
                if (v >> 24)
                    dp[k] = v;
            }
            x = se;
        }
    }
    for (x = 0; x < d->tw * d->th; x++)
        if (l->tiles[x])
            tile_update_flag(d, l->tiles[x], x % d->tw, x / d->tw);
    psd_t[1] += now_us() - t0;
    t0 = now_us();
    if (x0 < 0 || y0 < 0 || x0 + w > d->w || y0 + h > d->h) {
        l->ovf = ovf_from_buf(buf, x0, y0, w, h, d->w, d->h);
        if (psd_check) {
            /* Test: gegen den alten Weg pruefen */
            Ovf *ref;
            pk_buf = buf; pk_x = x0; pk_y = y0; pk_w = w; pk_h = h;
            ref = ovf_build(x0, y0, x0 + w, y0 + h, d->w, d->h, pk_get);
            if (!ref != !l->ovf || (ref && (ref->x != l->ovf->x || ref->y != l->ovf->y || ref->w != l->ovf->w ||
                ref->h != l->ovf->h || memcmp(ref->px, l->ovf->px, ref->w * ref->h * 4))))
                psd_check = 2;
            if (ref) FreeVec(ref);
        }
    }
    psd_t[2] += now_us() - t0;
    return TRUE;
}

static BOOL put_mask(Doc *d, Layer *l, const UBYTE *m, Rec *rc)
{
    LONG i, x, y, w = rc->mright - rc->mleft, n = w * (rc->mbottom - rc->mtop);
    /* ganz weiss (innen und aussen): wirkungslos, Speicher sparen */
    if (rc->mdef == 255) {
        for (i = 0; i < n && m[i] == 255; i++)
            ;
        if (i == n)
            return TRUE;
    }
    if (l->mask)                /* Korrekturebene: leere Tabelle schon angelegt */
        FreeVec(l->mask);
    if (!(l->mask = AllocVec(d->tw * d->th * sizeof(Tile *), MEMF_ANY | MEMF_CLEAR)))
        return FALSE;
    /* Aussenwert schwarz oder weiss: nur Kacheln im Maskenrechteck anlegen, die anderen
     * fehlen (mask_black sagt, welche Farbe sie haben); sonst alle */
    l->mask_black = rc->mdef == 0;
    for (i = 0; i < d->tw * d->th; i++) {
        LONG tx0 = (i % d->tw) << TILE_SHIFT, ty0 = (i / d->tw) << TILE_SHIFT;
        if ((rc->mdef == 0 || rc->mdef == 255) &&
            (tx0 + TILE_SIZE <= rc->mleft || tx0 >= rc->mright || ty0 + TILE_SIZE <= rc->mtop || ty0 >= rc->mbottom))
            continue;
        if (!(l->mask[i] = tile_new_gray(rc->mdef)))
            return FALSE;
    }
    for (y = rc->mtop < 0 ? 0 : rc->mtop; y < rc->mbottom && y < d->h; y++)
        for (x = rc->mleft < 0 ? 0 : rc->mleft; x < rc->mright && x < d->w; x++) {
            ULONG v = m[(y - rc->mtop) * w + (x - rc->mleft)];
            l->mask[(y >> TILE_SHIFT) * d->tw + (x >> TILE_SHIFT)]->px[((y & TILE_MASK) << TILE_SHIFT) |
                (x & TILE_MASK)] = 0xFF000000 | (v * 0x010101);
        }
    for (i = 0; i < d->tw * d->th; i++)
        if (l->mask[i])
            tile_update_flag(d, l->mask[i], i % d->tw, i / d->tw);
    l->mask_on = !(rc->mflags & 2);
    mask_compact(d, l);
    return TRUE;
}

static void d_none(void *ctx, const ULONG *path, const LONG *li, LONG depth, ULONG key, double v, ULONG e)
{
}

/* Globale Bloecke hinter den Ebenen: eingebettete Originale (lnk2/lnkD/lnk3, liFD) den
 * Smart-Objekt-Ebenen geben. Fehler hier lassen die Ebenen einfach Pixelebenen. */
static void smart_blocks(Rd *r, Rec *rec, LONG nl, LONG liend, LONG lmend)
{
    LONG i, need = 0;
    for (i = 0; i < nl; i++)
        need += rec[i].plcd && rec[i].lay && rec[i].lay->kind == LK_PIXEL;
    if (!need)
        return;
    seek_to(r, liend);
    skip(r, u32(r));            /* globale Maskeninfo */
    while (tell(r) + 12 <= lmend && !r->bad) {
        ULONG sig = u32(r), key = u32(r), len = u32(r);
        LONG bend = tell(r) + len;
        if (sig != K('8','B','I','M') && sig != K('8','B','6','4'))
            break;
        if (key == K('l','n','k','2') || key == K('l','n','k','D') || key == K('l','n','k','3')) {
            while (tell(r) + 16 <= bend && !r->bad) {
                ULONG hi = u32(r), ilen = u32(r), type, n, q, dhi, dlen;
                LONG iend = tell(r) + ilen;
                char uid[64];
                if (hi || iend > bend)
                    break;
                type = u32(r);
                u32(r);                         /* Version */
                n = u8(r);
                for (q = 0; q < n; q++) {
                    ULONG c = u8(r);
                    if (q < sizeof(uid) - 1)
                        uid[q] = (char)c;
                }
                uid[n < sizeof(uid) - 1 ? n : sizeof(uid) - 1] = 0;
                skip(r, u32(r) * 2);            /* Dateiname */
                u32(r); u32(r);                 /* Dateityp, Ersteller */
                dhi = u32(r);
                dlen = u32(r);
                if (u8(r)) {                    /* Deskriptor zum Oeffnen */
                    u32(r);
                    d_parse(r, d_none, NULL);
                }
                if (type == K('l','i','F','D') && !dhi && dlen > 0 && tell(r) + (LONG)dlen <= iend && !r->bad) {
                    BOOL used = FALSE;
                    for (i = 0; i < nl && !used; i++)
                        used = rec[i].plcd && rec[i].lay && !strcmp(rec[i].suid, uid);
                    if (used) {
                        UBYTE *data = AllocVec(dlen, MEMF_ANY);
                        SmartSrc *s = NULL;
                        if (data && rd_bytes(r, data, dlen))
                            s = smart_from_file(data, dlen);
                        else if (data)
                            FreeVec(data);
                        for (i = 0; s && i < nl; i++) {
                            Rec *rc = &rec[i];
                            Layer *l = rc->lay;
                            if (!rc->plcd || !l || l->kind != LK_PIXEL || strcmp(rc->suid, uid))
                                continue;
                            smart_set(l, s);
                            l->sm[0] = (rc->sq[2] - rc->sq[0]) / s->w;
                            l->sm[3] = (rc->sq[3] - rc->sq[1]) / s->w;
                            l->sm[1] = (rc->sq[6] - rc->sq[0]) / s->h;
                            l->sm[4] = (rc->sq[7] - rc->sq[1]) / s->h;
                            l->sm[2] = rc->sq[0];
                            l->sm[5] = rc->sq[1];
                        }
                        if (s && !s->refs) {    /* keine Ebene genommen */
                            smart_ref(s);
                            smart_unref(s);
                        }
                    }
                }
                seek_to(r, (iend + 3) & ~3);
            }
        }
        seek_to(r, (bend + 3) & ~3);
    }
}

static Doc *parse(Rd *r, char *err)
{
    ULONG w, h, depth, mode, lmlen, lilen;
    LONG lmend, liend, nl, i, k, dep = 0, created = 0;
    Rec *rec = NULL;
    Doc *d = NULL;
    UBYTE *row = NULL;
    BOOL first = TRUE;

    if (u32(r) != K('8','B','P','S') || u16(r) != 1)
        return NULL;
    skip(r, 6);
    u16(r);                     /* Kanaele */
    h = u32(r);
    w = u32(r);
    depth = u16(r);
    mode = u16(r);
    if (depth != 8 || (mode != 3 && mode != 1) || w < 1 || h < 1 || w > 16000 || h > 16000)
        return NULL;            /* stb_image versuchen */
    skip(r, u32(r));            /* Farbmodus-Daten */
    {
        /* Bild-Ressourcen: nur das globale Licht (1037) */
        LONG rend = (LONG)u32(r);
        rend += tell(r);
        psd_angle = 120;
        while (tell(r) + 12 <= rend && !r->bad) {
            ULONG id, sz, nl2;
            if (u32(r) != K('8','B','I','M'))
                break;
            id = u16(r);
            nl2 = u8(r);
            skip(r, nl2 + !(nl2 & 1));      /* Pascal-Name, gerade aufgefuellt */
            sz = u32(r);
            if (id == 1037 && sz >= 4) {
                psd_angle = (LONG)u32(r);
                sz -= 4;
            }
            skip(r, sz + (sz & 1));
        }
        seek_to(r, rend);
    }
    lmlen = u32(r);
    lmend = tell(r) + lmlen;
    if (r->bad || !lmlen)
        return NULL;
    lilen = u32(r);
    liend = tell(r) + lilen;
    if (!lilen || liend > lmend)
        return NULL;
    nl = (WORD)u16(r);
    if (nl < 0)
        nl = -nl;
    if (!nl || nl > 2000)
        return NULL;
    if (!(rec = AllocVec(nl * sizeof(Rec), MEMF_ANY | MEMF_CLEAR))) {
        strcpy(err, "Not enough memory");
        return NULL;
    }
    /* 1. Ebenen-Datensaetze */
    for (i = 0; i < nl && !r->bad; i++) {
        Rec *rc = &rec[i];
        ULONG nlen;
        LONG eend;
        rc->top = (LONG)u32(r); rc->left = (LONG)u32(r);
        rc->bottom = (LONG)u32(r); rc->right = (LONG)u32(r);
        rc->nch = u16(r);
        if (rc->nch > 32) {
            r->bad = TRUE;
            break;
        }
        for (k = 0; k < rc->nch; k++) {
            rc->chid[k] = (WORD)u16(r);
            rc->chlen[k] = u32(r);
        }
        if (u32(r) != K('8','B','I','M')) {
            r->bad = TRUE;
            break;
        }
        rc->bkey = u32(r);
        rc->opacity = u8(r);
        rc->clip = u8(r);
        rc->flags = u8(r);
        u8(r);
        rc->fill = 255;
        eend = (LONG)u32(r);
        eend += tell(r);
        if (eend > liend) {
            r->bad = TRUE;
            break;
        }
        /* Maske */
        {
            LONG mlen = (LONG)u32(r), mend = tell(r) + mlen;
            if (mlen >= 18) {
                rc->mtop = (LONG)u32(r); rc->mleft = (LONG)u32(r);
                rc->mbottom = (LONG)u32(r); rc->mright = (LONG)u32(r);
                rc->mdef = u8(r);
                rc->mflags = u8(r);
                rc->hasmask = TRUE;
            }
            seek_to(r, mend);
        }
        skip(r, u32(r));        /* Blending Ranges */
        nlen = u8(r);
        {
            UBYTE nb[256];
            rd_bytes(r, nb, nlen);
            for (k = 0; k < (LONG)nlen && k < 31; k++)
                rc->name[k] = nb[k];
            rc->name[k] = 0;
        }
        skip(r, ((nlen + 1 + 3) & ~3) - 1 - nlen);
        /* Zusatzinformationen */
        while (tell(r) + 12 <= eend && !r->bad) {
            ULONG sig = u32(r), key = u32(r), len = u32(r);
            LONG nx = tell(r) + len;
            if (sig != K('8','B','I','M') && sig != K('8','B','6','4'))
                break;
            if (key == K('l','u','n','i'))
                utf16_name(r, rc->name, sizeof(rc->name));
            else if (key == K('P','l','L','d') && len >= 100 && len < 65536) {
                /* Smart-Objekt: Kennung, Ecken; Verkruemmung nur "warpNone" */
                if (u32(r) == K('p','l','c','L') && u32(r) == 3) {
                    ULONG n = u8(r), q;
                    UBYTE *rest;
                    LONG rl;
                    for (q = 0; q < n; q++) {
                        ULONG c = u8(r);
                        if (q < sizeof(rc->suid) - 1)
                            rc->suid[q] = (char)c;
                    }
                    rc->suid[n < sizeof(rc->suid) - 1 ? n : sizeof(rc->suid) - 1] = 0;
                    u32(r); u32(r); u32(r); u32(r);     /* Seite, Seiten, Glaettung, Art */
                    for (q = 0; q < 8; q++)
                        rc->sq[q] = (float)d_double(r);
                    rl = nx - tell(r);
                    if (rl > 0 && (rest = AllocVec(rl + 1, MEMF_ANY))) {
                        LONG a, warp_none = FALSE;
                        rd_bytes(r, rest, rl);
                        for (a = 0; a + 9 <= rl; a++)
                            if (!memcmp(rest + a, "warpStyle", 9)) {
                                LONG b;
                                for (b = a + 9; b + 8 <= rl && b < a + 40; b++)
                                    if (!memcmp(rest + b, "warpNone", 8))
                                        warp_none = TRUE;
                                break;
                            }
                        FreeVec(rest);
                        /* Parallelogramm: oben links + unten rechts = oben rechts + unten links */
                        rc->plcd = warp_none && rc->suid[0] &&
                                   fabsf(rc->sq[0] + rc->sq[4] - rc->sq[2] - rc->sq[6]) < 0.5f &&
                                   fabsf(rc->sq[1] + rc->sq[5] - rc->sq[3] - rc->sq[7]) < 0.5f;
                    }
                }
            }
            else if (key == K('l','s','c','t') || key == K('l','s','d','k')) {
                rc->section = u32(r);
                if (len >= 12) {
                    u32(r);
                    rc->pass = u32(r) == K('p','a','s','s');
                }
            } else if (key == K('i','O','p','a'))
                rc->fill = u8(r);
            else if (key == K('l','e','v','l') && len >= 12) {
                /* Version, dann Saetze zu 5 Werten: RGB, dann R, G, B */
                LONG c, n = (len - 2) / 10;
                AdjInfo *a = &rc->ax;
                adjust_defaults(a, CMD_ADJ_LEVELS);
                u16(r);
                for (c = 0; c < 4 && c < n; c++) {
                    LONG *l = c ? a->lv[c - 1] : a->v;
                    l[0] = u16(r);              /* Input Black */
                    l[2] = u16(r);              /* Input White */
                    l[3] = u16(r);              /* Output Black */
                    l[4] = u16(r);              /* Output White */
                    l[1] = u16(r);              /* Gamma * 100 */
                    if (c && !l[0] && l[2] == 255 && !l[3] && l[4] == 255 && l[1] == 100)
                        l[1] = 0;               /* Kanal neutral */
                }
                if (mode == 1) {
                    /* Graustufen: der Graukanal steht als Kanal 1 */
                    if (a->lv[0][1])
                        memcpy(a->v, a->lv[0], 5 * sizeof(LONG));
                    memset(a->lv, 0, sizeof(a->lv));
                }
                rc->adj_cmd = CMD_ADJ_LEVELS;
                rc->full = TRUE;
                rc->adjust = TRUE;
            } else if (key == K('c','u','r','v') && len >= 7) {
                /* Bitmaske der Kanaele (0 = RGB, 1..3 = R, G, B), je Kurve Punkte (aus, ein) */
                AdjInfo *a = &rc->ax;
                ULONG bits, b;
                adjust_defaults(a, CMD_ADJ_CURVES);
                u8(r);
                u16(r);
                bits = u32(r);
                for (b = 0; b < 32 && !r->bad && tell(r) + 2 <= nx; b++) {
                    LONG n, k;
                    if (!(bits & (1UL << b)))
                        continue;
                    LONG c = mode == 1 ? (b <= 1 ? 0 : 4) : (LONG)b;    /* Graustufen: Kanal 1 = Grau */
                    n = u16(r);
                    for (k = 0; k < n; k++) {
                        LONG o = u16(r), in = u16(r);
                        if (c < 4 && k < CURVE_MAXPTS) {
                            a->curves[c].x[k] = in;
                            a->curves[c].y[k] = o;
                        }
                    }
                    if (c < 4)
                        a->curves[c].n = n < CURVE_MAXPTS ? n : CURVE_MAXPTS;
                }
                rc->adj_cmd = CMD_ADJ_CURVES;
                rc->full = TRUE;
                rc->adjust = TRUE;
            } else if (key == K('e','x','p','A') && len >= 14) {
                AdjInfo *a = &rc->ax;
                float ex, off, ga;
                adjust_defaults(a, CMD_ADJ_EXPOSURE);
                u16(r);
                ex = rd_float(r); off = rd_float(r); ga = rd_float(r);
                a->v[0] = (LONG)(ex * 100.0f + (ex < 0 ? -0.5f : 0.5f));
                a->v[1] = (LONG)(off * 100.0f + (off < 0 ? -0.5f : 0.5f));
                a->v[2] = (LONG)(ga * 100.0f + 0.5f);
                rc->adj_cmd = CMD_ADJ_EXPOSURE;
                rc->full = TRUE;
                rc->adjust = TRUE;
            } else if (key == K('b','l','n','c') && len >= 19) {
                AdjInfo *a = &rc->ax;
                LONG g, k;
                adjust_defaults(a, CMD_ADJ_COLORBAL);
                for (g = 0; g < 3; g++)
                    for (k = 0; k < 3; k++)
                        *av(a, g * 4 + 1 + k) = (WORD)u16(r);
                *av(a, 12) = u8(r) != 0;
                rc->adj_cmd = CMD_ADJ_COLORBAL;
                rc->full = TRUE;
                rc->adjust = TRUE;
            } else if (key == K('s','e','l','c') && len >= 84) {
                AdjInfo *a = &rc->ax;
                LONG g, k;
                adjust_defaults(a, CMD_ADJ_SELCOLOR);
                u16(r);
                *av(a, 45) = u16(r) != 0;      /* 0 relativ, 1 absolut */
                skip(r, 8);                     /* erster Satz unbenutzt */
                for (g = 0; g < 9; g++)
                    for (k = 0; k < 4; k++)
                        *av(a, g * 5 + 1 + k) = (WORD)u16(r);
                rc->adj_cmd = CMD_ADJ_SELCOLOR;
                rc->full = TRUE;
                rc->adjust = TRUE;
            } else if (key == K('m','i','x','r') && len >= 44) {
                AdjInfo *a = &rc->ax;
                LONG g, k, m;
                adjust_defaults(a, CMD_ADJ_CHMIX);
                u16(r);
                m = u16(r);
                for (g = 0; g < 3; g++) {
                    LONG w[5];
                    for (k = 0; k < 5; k++)
                        w[k] = (WORD)u16(r);
                    *av(a, g * 5 + 1) = w[0];
                    *av(a, g * 5 + 2) = w[1];
                    *av(a, g * 5 + 3) = w[2];
                    *av(a, g * 5 + 4) = w[4];
                }
                *av(a, 15) = m != 0;
                rc->adj_cmd = CMD_ADJ_CHMIX;
                rc->full = TRUE;
                rc->adjust = TRUE;
            } else if (key == K('p','h','f','l') && len >= 17) {
                AdjInfo *a = &rc->ax;
                ULONG ver = u16(r), col;
                adjust_defaults(a, CMD_ADJ_PHOTOFLT);
                if (ver == 3) {         /* XYZ, je 32 Bit (Wert * 10000?) */
                    float X = (LONG)u32(r) / 100000.0f, Y = (LONG)u32(r) / 100000.0f, Z = (LONG)u32(r) / 100000.0f;
                    col = xyz_rgb(X, Y, Z);
                } else
                    col = rd_pscolor(r);
                a->v[0] = col;
                a->v[1] = (LONG)u32(r);
                a->v[2] = u8(r) != 0;
                rc->adj_cmd = CMD_ADJ_PHOTOFLT;
                rc->full = TRUE;
                rc->adjust = TRUE;
            } else if (key == K('g','r','d','m') && len >= 12) {
                /* Verlauf: erster und letzter Farbstopp */
                AdjInfo *a = &rc->ax;
                LONG n, k, ver;
                adjust_defaults(a, CMD_ADJ_GRADMAP);
                ver = u16(r);
                a->v[2] = u8(r) != 0;           /* umgekehrt */
                u8(r);
                if (ver >= 3)
                    u32(r);                     /* Methode: Gcls, Lnr , Perc */
                skip(r, u32(r) * 2);            /* Name */
                n = u16(r);
                for (k = 0; k < n && !r->bad && tell(r) + 20 <= nx; k++) {
                    ULONG c;
                    u32(r); u32(r);
                    c = rd_pscolor(r);
                    u16(r);
                    if (k == 0) a->v[0] = c;
                    a->v[1] = c;
                }
                rc->adj_cmd = CMD_ADJ_GRADMAP;
                rc->full = TRUE;
                rc->adjust = TRUE;
            } else if ((key == K('v','i','b','A') || key == K('b','l','w','h')) && len >= 8) {
                AdjInfo *a = &rc->ax;
                adjust_defaults(a, key == K('v','i','b','A') ? CMD_ADJ_VIBRANCE : CMD_ADJ_BW);
                if (u32(r) == 16)
                    d_parse(r, adj_item, rc);
                if (a->cmd == CMD_ADJ_BW) {
                    LONG h, s;
                    rgb_hs((ULONG)a->x[10], &h, &s);
                    *av(a, 7) = h;
                    *av(a, 8) = s;
                    a->x[10] = 0;
                }
                rc->adj_cmd = a->cmd;
                rc->full = TRUE;
                rc->adjust = TRUE;
            } else if (key == K('h','u','e','2') && len >= 16) {
                LONG colorize;
                u16(r);
                colorize = u8(r);
                u8(r);
                u16(r); u16(r); u16(r);         /* Einfaerben: nicht unterstuetzt */
                rc->adj_v[0] = (WORD)u16(r);    /* Master: Farbton, Saettigung, Helligkeit */
                rc->adj_v[1] = (WORD)u16(r);
                rc->adj_v[2] = (WORD)u16(r);
                rc->adj_cmd = colorize ? 0 : CMD_ADJ_HUESAT;
                rc->adjust = TRUE;
            } else if (key == K('b','r','i','t') && len >= 4) {
                rc->adj_v[0] = (WORD)u16(r);
                rc->adj_v[1] = (WORD)u16(r);
                rc->adj_cmd = CMD_ADJ_BRICON;
                rc->adjust = TRUE;
            } else if (key == K('n','v','r','t')) {
                rc->adj_cmd = CMD_ADJ_INVERT;
                rc->adjust = TRUE;
            } else if (key == K('t','h','r','s') && len >= 2) {
                rc->adj_v[0] = u16(r);
                rc->adj_cmd = CMD_ADJ_THRESH;
                rc->adjust = TRUE;
            } else if (key == K('p','o','s','t') && len >= 2) {
                rc->adj_v[0] = u16(r);
                rc->adj_cmd = CMD_ADJ_POSTER;
                rc->adjust = TRUE;
            } else if (key == K('l','r','F','X') && len >= 4 && !rc->fx2)
                read_lrfx(r, rc, tell(r) + len);
            else if ((key == K('l','f','x','2') || key == K('l','m','f','x')) && len >= 16) {
                /* volle Ebenenstile: Deskriptor (lmfx ersetzt lfx2) */
                u32(r);
                if (u32(r) == 16) {
                    memset(&rc->fx, 0, sizeof(rc->fx));
                    rc->has_fx = FALSE;
                    rc->fx2 = TRUE;
                    d_parse(r, fx_item, rc);
                }
            } else if ((key == K('S','o','C','o') || key == K('G','d','F','l')) && len >= 8) {
                LONG k2;
                rc->fill_cmd = key == K('S','o','C','o') ? CMD_FILL_SOLID : CMD_FILL_GRAD;
                for (k2 = 0; k2 < 6; k2++)
                    rc->adj_v[k2] = 0;
                rc->adj_v[1] = 0xFFFFFF;
                rc->adj_v[3] = 100;
                rc->adjust = TRUE;
                if (u32(r) == 16)
                    d_parse(r, fill_item, rc);
                rc->adj_cmd = rc->fill_cmd;
            }
            else if (key == K('l','e','v','l') || key == K('c','u','r','v') || key == K('h','u','e','2') ||
                     key == K('b','r','i','t') || key == K('n','v','r','t') || key == K('p','o','s','t') ||
                     key == K('t','h','r','s') || key == K('b','l','n','c') || key == K('s','e','l','c') ||
                     key == K('m','i','x','r') || key == K('e','x','p','A') || key == K('v','i','b','A') ||
                     key == K('p','h','f','l') || key == K('g','r','d','m') || key == K('C','g','E','d') ||
                     key == K('P','t','F','l'))
                rc->adjust = TRUE;
            if (key == K('v','m','s','k') || key == K('v','s','m','s'))
                rc->vmask = TRUE;
            if (key == K('P','t','F','l'))
                rc->pattern = TRUE;
            seek_to(r, nx);
        }
        seek_to(r, eend);
        if ((rc->fill_cmd && rc->vmask) || rc->pattern) {
            /* Formebene bzw. Muster: die mitgespeicherten Pixel uebernehmen */
            rc->adjust = FALSE;
            rc->adj_cmd = 0;
            rc->fill_cmd = 0;
        }
        if (rc->bkey == K('p','a','s','s'))
            rc->pass = TRUE;
        if (rc->section != 3)
            created++;
    }
    if (r->bad)
        goto damaged;
    if (created > MAX_LAYERS) {
        sprintf(err, "This file has %ld layers (AmiPixelShop supports %ld)", (long)created, (long)MAX_LAYERS);
        goto fail;
    }

    if (!(d = doc_new(w, h, DOC_EMPTY)) || !(row = AllocVec(2 * (w > 32000 ? w : 32000) + 16, MEMF_ANY)))
        goto nomem;

    /* 2. Kanaldaten, Ebenen von unten nach oben anlegen */
    for (i = 0; i < nl; i++) {
        Rec *rc = &rec[i];
        LONG lw = rc->right - rc->left, lh = rc->bottom - rc->top;
        LONG mw = rc->mright - rc->mleft, mh = rc->mbottom - rc->mtop;
        ULONG *buf = NULL;
        UBYTE *mbuf = NULL;
        Layer *l;
        LONG chstart = tell(r), off = 0;

        if (lw < 0 || lh < 0) {
            lw = lh = 0;        /* leere Ebene (Photoshop schreibt z. B. 0 x -1) */
            rc->right = rc->left;
            rc->bottom = rc->top;
        }
        if (lw > 30000 || lh > 30000 || mw > 30000 || mh > 30000)
            goto damaged;
        if (rc->section == 3) {         /* Gruppenende (unten): Inhalt beginnt */
            for (k = 0; k < rc->nch; k++)
                off += rc->chlen[k];
            seek_to(r, chstart + off);
            dep++;
            continue;
        }
        if (rc->section == 1 || rc->section == 2)
            dep = dep > 0 ? dep - 1 : 0;
        if (first) {
            l = d->layers[0];
            strcpy(l->name, rc->name);
            first = FALSE;
        } else {
            if (d->nlayers >= MAX_LAYERS || !(l = layer_new(d, rc->name)))
                goto nomem;
            d->layers[d->nlayers++] = l;
        }
        l->opacity = rc->opacity;
        l->fill = rc->fill;
        l->visible = !(rc->flags & 2);
        l->mode = blend_mode(rc->bkey);
        l->clip = rc->clip != 0;
        l->depth = dep < MAX_DEPTH ? dep : MAX_DEPTH - 1;
        if (rc->section == 1 || rc->section == 2) {
            l->kind = LK_GROUP;
            l->pass = rc->pass;
            l->collapsed = rc->section == 2;
            l->clip = 0;
        } else if (rc->adjust && rc->adj_cmd &&
                   (l->adj = AllocVec(sizeof(AdjInfo), MEMF_ANY | MEMF_CLEAR)) &&
                   (l->mask = AllocVec(d->tw * d->th * sizeof(Tile *), MEMF_ANY | MEMF_CLEAR))) {
            /* Korrekturebene: Werte uebernehmen, Maske kommt ggf. aus Kanal -2 */
            LONG k2;
            l->kind = LK_ADJUST;
            l->mask_on = 1;
            adjust_defaults(l->adj, rc->adj_cmd);
            if (rc->full) {
                *l->adj = rc->ax;
                l->adj->cmd = rc->adj_cmd;
                adjust_sanitize(l->adj);
            } else if (rc->adj_cmd != CMD_ADJ_INVERT)
                for (k2 = 0; k2 < 6; k2++)
                    l->adj->v[k2] = rc->adj_v[k2];
            if (rc->adj_cmd == CMD_ADJ_LEVELS) {
                if (!l->adj->v[1])
                    l->adj->v[1] = 100;
                if (!l->adj->v[2])
                    l->adj->v[2] = 255;
                if (!l->adj->v[4])
                    l->adj->v[4] = 255;
            }
        } else if (rc->adjust) {
            if (l->adj) {
                FreeVec(l->adj);
                l->adj = NULL;
            }
            l->visible = 0;     /* Korrekturebene: nicht unterstuetzt */
            strcpy(l->name, "(Adjustment) ");
            strncat(l->name, rc->name, 31 - strlen(l->name));
        }
        rc->lay = l;
        if (rc->has_fx && l->kind == LK_PIXEL && (l->fx = AllocVec(sizeof(LayerFx), MEMF_ANY))) {
            *l->fx = rc->fx;
            fx_sanitize(l->fx);
            if (l->fx->st_size < 1)
                l->fx->st_size = 3;
        }
        if (lw > 0 && lh > 0 && l->kind == LK_PIXEL) {
            if (!(buf = AllocVec(lw * lh * 4, MEMF_ANY)))
                goto nomem;
            for (k = 0; k < lw * lh; k++)
                buf[k] = 0xFF000000;
        }
        if (rc->hasmask && mw > 0 && mh > 0 && !(mbuf = AllocVec(mw * mh, MEMF_ANY | MEMF_CLEAR))) {
            if (buf) FreeVec(buf);
            goto nomem;
        }
        psd_t[3] = now_us();
        for (k = 0; k < rc->nch; k++) {
            WORD id = rc->chid[k];
            seek_to(r, chstart + off);
            if (id == -2 && mbuf)
                read_channel(r, mw, mh, mbuf, 1, row, rc->chlen[k]);
            else if (buf && id >= -1 && id <= 2) {
                /* ARGB in Big-Endian-Bytes: A=0, R=1, G=2, B=3 */
                LONG byte = id == -1 ? 0 : id + 1;
                read_channel(r, lw, lh, (UBYTE *)buf + byte, 4, row, rc->chlen[k]);
            }
            off += rc->chlen[k];
        }
        psd_t[0] += now_us() - psd_t[3];
        seek_to(r, chstart + off);
        if (r->bad || chstart + off > liend) {
            if (buf) FreeVec(buf);
            if (mbuf) FreeVec(mbuf);
            goto damaged;
        }
        if (buf && mode == 1)       /* Graustufen: G und B von R */
            for (k = 0; k < lw * lh; k++) {
                ULONG v = (buf[k] >> 16) & 0xFF;
                buf[k] = (buf[k] & 0xFF000000) | (v * 0x010101);
            }
        if (buf) {
            BOOL ok = put_pixels(d, l, buf, rc->left, rc->top, lw, lh);
            FreeVec(buf);
            if (!ok) {
                if (mbuf) FreeVec(mbuf);
                goto nomem;
            }
        }
        if (mbuf) {
            BOOL ok = put_mask(d, l, mbuf, rc);
            FreeVec(mbuf);
            if (!ok)
                goto nomem;
        }
    }
    smart_blocks(r, rec, nl, liend, lmend);
    FreeVec(rec);
    FreeVec(row);
    d->active = d->nlayers - 1;
    while (d->active > 0 && !d->layers[d->active]->visible)
        d->active--;
    d->layer_counter = d->nlayers;
    for (i = 0; i < d->nlayers; i++)
        if (d->layers[i]->kind == LK_GROUP)
            d->group_counter++;
    return d;
damaged:
    strcpy(err, "The PSD file is damaged or uses an unsupported feature");
    goto fail;
nomem:
    strcpy(err, "Not enough memory");
fail:
    if (rec) FreeVec(rec);
    if (row) FreeVec(row);
    if (d) doc_free(d);
    return NULL;
}

Doc *load_psd(const char *path, char *err)
{
    Rd *r = AllocVec(sizeof(Rd), MEMF_ANY | MEMF_CLEAR);
    Doc *d;
    if (!r) {
        strcpy(err, "Not enough memory");
        return NULL;
    }
    if (!(r->fh = Open(path, MODE_OLDFILE))) {
        FreeVec(r);
        strcpy(err, "File not found");
        return NULL;
    }
    d = parse(r, err);
    Close(r->fh);
    FreeVec(r);
    return d;
}
