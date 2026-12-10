/*
 * move.c - Verschieben-Werkzeug
 *
 * Ohne Auswahl: die ganze aktive Ebene wird verschoben; bei einer Gruppe alle
 *               Pixelebenen darin (je Ebene ein Zustand in slot[], Undo als
 *               verkettete Eintraege, Textpositionen ueber einen Struktur-Eintrag).
 * Mit Auswahl:  die ausgewaehlten Pixel werden herausgeloest ("schwebend"),
 *               es bleibt ein Loch, und die Auswahl wandert mit.
 * Waehrend des Ziehens wird die Ebene immer aus den Originalkacheln neu
 * aufgebaut; am Ende wandern die Originale ins Undo.
 */
#include <exec/types.h>
#include <exec/memory.h>
#include <proto/exec.h>
#include <string.h>
#include "apx.h"

static BOOL mv_active, mv_float;
static Layer *mv_layer;
static Tile **mv_orig;          /* Kopien aller Kacheln vor dem Verschieben */
static Tile **mv_base;          /* Ebene mit Loch (nur bei Auswahl) */
static UBYTE *mv_base_own;      /* mv_base[i] gehoert uns (sonst = mv_orig[i]) */
static UBYTE *mv_touched;       /* Kachel wurde veraendert */
static ULONG *fpx;              /* schwebende Pixel (straight ARGB) */
static UBYTE *fsel;             /* Auswahlmaske dazu */
static LONG fx0, fy0, fw, fh;   /* Lage beim Start */
static LONG cur_dx, cur_dy;
static UndoRec *mv_text_undo;   /* Textebene: Position im Undo mitfuehren */
static Ovf *mv_ovf;             /* Ueberhang vor dem Verschieben (gehoert weiter der Ebene) */

/* Gruppe: Zustand je Ebene; mv_layer/mv_orig/... zeigen auf den gerade bearbeiteten */
static struct { Layer *l; Tile **orig; UBYTE *touched; Ovf *ovf; } slot[MAX_LAYERS];
static LONG nslot;
static BOOL mv_group;
static BOOL mv_first;            /* erster Schritt: uebernommene Kacheln neu zeichnen */
static BOOL mv_stolen, mv_shifted;  /* Originale uebernommen statt kopiert / schon verschoben */
static LONG mv_hi;              /* oberste bewegte Ebene: was darueber liegt, bleibt gleich */

static void use_slot(LONG k)
{
    mv_layer = slot[k].l;
    mv_orig = slot[k].orig;
    mv_touched = slot[k].touched;
    mv_ovf = slot[k].ovf;
}

BOOL move_active(void)
{
    return mv_active;
}

static LONG ntiles(void)
{
    return doc->tw * doc->th;
}

/* n Pixel ab (sx,sy) aus einer Kachelmenge lesen, ausserhalb = 0 */
static void fetch_row(Tile **src, LONG sx, LONG sy, LONG n, ULONG *dst)
{
    if (sy < 0 || sy >= doc->h) {
        memset(dst, 0, n * 4);
        return;
    }
    while (n > 0) {
        LONG k;
        if (sx < 0) {
            k = -sx < n ? -sx : n;
            memset(dst, 0, k * 4);
        } else if (sx >= doc->w) {
            memset(dst, 0, n * 4);
            return;
        } else {
            Tile *t = src[(sy >> TILE_SHIFT) * doc->tw + (sx >> TILE_SHIFT)];
            LONG off = sx & TILE_MASK;
            k = TILE_SIZE - off;
            if (k > n) k = n;
            if (sx + k > doc->w) k = doc->w - sx;
            if (t)
                memcpy(dst, t->px + ((sy & TILE_MASK) << TILE_SHIFT) + off, k * 4);
            else
                memset(dst, 0, k * 4);
        }
        dst += k;
        sx += k;
        n -= k;
    }
}

/* Teile der Zeile ausserhalb der Arbeitsflaeche aus dem alten Ueberhang */
static void fetch_ovf(LONG sx, LONG sy, LONG n, ULONG *dst)
{
    LONG i, a, b;
    if (!mv_ovf)
        return;
    if (sy < 0 || sy >= doc->h) {
        a = n;                  /* ganze Zeile draussen */
        b = 0;
    } else {
        a = -sx < n ? -sx : n;  /* links draussen: 0..a */
        b = doc->w - sx > 0 ? doc->w - sx : 0;  /* rechts draussen: b..n */
    }
    for (i = 0; i < a; i++)
        dst[i] = ovf_get(mv_ovf, sx + i, sy);
    for (i = b > a ? b : a; i < n; i++)
        dst[i] = ovf_get(mv_ovf, sx + i, sy);
}

/* Inhalt vor dem Verschieben (Flaeche + Ueberhang) */
static ULONG src_get(LONG x, LONG y)
{
    if (x >= 0 && y >= 0 && x < doc->w && y < doc->h) {
        Tile *t = mv_orig[(y >> TILE_SHIFT) * doc->tw + (x >> TILE_SHIFT)];
        return t ? t->px[((y & TILE_MASK) << TILE_SHIFT) | (x & TILE_MASK)] : 0;
    }
    return mv_ovf ? ovf_get(mv_ovf, x, y) : 0;
}

static ULONG shifted_get(LONG x, LONG y)
{
    return src_get(x - cur_dx, y - cur_dy);
}

/* straight-alpha src-over */
static ULONG over(ULONG d, ULONG s)
{
    ULONG sa = s >> 24, da, oa, inv;
    if (!sa)
        return d;
    if (sa == 255)
        return s;
    da = ((d >> 24) * (255 - sa) * 257 + 0x8080) >> 16;
    oa = sa + da;
    inv = inv_tab[oa];
    return (oa << 24)
         | (((((s >> 16) & 0xFF) * sa + ((d >> 16) & 0xFF) * da) * inv >> 16) << 16)
         | (((((s >> 8) & 0xFF) * sa + ((d >> 8) & 0xFF) * da) * inv >> 16) << 8)
         | (((s & 0xFF) * sa + (d & 0xFF) * da) * inv >> 16);
}

/* Ziel-Kachel bereitstellen (oder NULL bei Speichermangel) */
static Tile *dest_tile(LONG idx)
{
    Tile *t = mv_layer->tiles[idx];
    if (!t && (t = tile_new()))
        mv_layer->tiles[idx] = t;
    return t;
}

static void finish_tile(LONG idx)
{
    Tile *t = mv_layer->tiles[idx];
    LONG tx = idx % doc->tw, ty = idx / doc->tw;
    if (t) {
        tile_update_flag(doc, t, tx, ty);
        if (t->flag == TF_EMPTY) {
            FreeVec(t);
            mv_layer->tiles[idx] = NULL;
        }
    }
    mv_touched[idx] = 1;
    doc_mark_dirty(tx, ty);
}

/* ---- Maske mitverschieben (verknuepft) oder allein (Kette aus, Maske aktiv) ---- */

static Layer *mm_layer;         /* Ebene, deren Maske bewegt wird (NULL: keine) */
static UBYTE *mm_snap;          /* Maske vor dem Verschieben als Grau, w*h */
static Tile **mm_orig;          /* Original-Kacheln (gehoeren ans Undo, falls verschoben) */
static UBYTE mm_def;            /* Wert fuer neu aufgedeckte Bereiche */
static BOOL mm_moved, mm_only;
static LONG mm_dx, mm_dy;
static Ovf *mm_ovf;             /* Masken-Ueberhang vor dem Verschieben */
static WORD *mm_suni;           /* je Kachel des Schnappschusses: einheitlicher Wert, -1 = gemischt */
static WORD *mm_cuni;           /* je Kachel der Maske jetzt: einheitlicher Wert, -1 = gemischt */

/* Vorschau beim Ziehen einer Ebene mit verknuepfter Maske: Pixel einmal mit der Maske
 * verrechnet, Maske solange aus. Gezogen wird dann nur noch eine Ebene, deren
 * ausgeblendete Teile leer sind; die Maske wird erst am Ende einmal verschoben. */
static BOOL pv_on;
static Tile **pv_real;          /* echte Originale (mv_orig zeigt waehrend der Vorschau auf die verrechneten) */
static Ovf *pv_real_ovf, *pv_ovf;
static UBYTE pv_mask_on;
static Tile *pv_pool;           /* alle verrechneten Kacheln in einem Block (schneller als einzeln) */
static UBYTE *mv_lag;
static BOOL mv_lag_any;
/* Abstand der Kacheln im Block: sizeof(Tile) ist nur durch 2 teilbar; ohne Aufrunden lag jede
 * zweite Kachel schief, und CopyMemQuick (MOVE16 auf 68040/Emu68) kopierte dorthin Muell -
 * quadratische Fehler beim Ziehen. Darum jede Kachel auf 16 Byte ausgerichtet. */
#define PV_STRIDE ((sizeof(Tile) + 15) & ~15UL)

/* Maske vor dem Verschieben an (x, y): innen Schnappschuss, aussen Ueberhang;
 * 0 = nichts bekannt */
static ULONG mm_src(LONG x, LONG y)
{
    if (x >= 0 && y >= 0 && x < doc->w && y < doc->h)
        return 0xFF000000 | mm_snap[y * doc->w + x];
    return mm_ovf ? ovf_get(mm_ovf, x, y) : 0;
}

static ULONG mm_shifted(LONG x, LONG y)
{
    return mm_src(x - mm_dx, y - mm_dy);
}

static void mm_begin(Layer *l)
{
    LONG w = doc->w, h = doc->h, n = ntiles(), x, y, white = 0, cnt = 0;
    mm_layer = NULL;
    mm_moved = FALSE;
    if (!l || !l->mask)
        return;
    mm_snap = AllocVec(w * h, MEMF_ANY);
    mm_orig = AllocVec(n * sizeof(Tile *), MEMF_ANY);
    if (!mm_snap || !mm_orig) {
        if (mm_snap) FreeVec(mm_snap);
        if (mm_orig) FreeVec(mm_orig);
        mm_snap = NULL;
        mm_orig = NULL;
        return;
    }
    /* Schnappschuss kachelweise; dabei je Kachel feststellen, ob sie einheitlich ist */
    mm_suni = AllocVec(n * sizeof(WORD) * 2, MEMF_ANY);
    mm_cuni = mm_suni ? mm_suni + n : NULL;
    {
        LONG tx, ty;
        for (ty = 0; ty < doc->th; ty++)
            for (tx = 0; tx < doc->tw; tx++) {
                LONG idx = ty * doc->tw + tx, x0 = tx << TILE_SHIFT, y0 = ty << TILE_SHIFT;
                LONG vw = w - x0 < TILE_SIZE ? w - x0 : TILE_SIZE, vh = h - y0 < TILE_SIZE ? h - y0 : TILE_SIZE;
                const Tile *t = mask_tile(l, idx);
                WORD u;
                if (!t) {
                    u = 255;
                    for (y = 0; y < vh; y++)
                        memset(mm_snap + (y0 + y) * w + x0, 255, vw);
                } else {
                    UBYTE v0 = (UBYTE)t->px[0];
                    ULONG diff = 0;
                    for (y = 0; y < vh; y++) {
                        UBYTE *d = mm_snap + (y0 + y) * w + x0;
                        const ULONG *sp = t->px + (y << TILE_SHIFT);
                        for (x = 0; x < vw; x++) {
                            UBYTE v = (UBYTE)sp[x];
                            d[x] = v;
                            diff |= v ^ v0;
                        }
                    }
                    u = diff ? -1 : v0;
                }
                if (mm_suni)
                    mm_suni[idx] = u;
            }
        if (mm_suni)
            CopyMem(mm_suni, mm_cuni, n * sizeof(WORD));
    }
    /* Rand zaehlen: aussen gilt, was am Rand ueberwiegt (Photoshop: Maske laeuft weiter) */
    for (x = 0; x < w; x++) {
        white += (mm_snap[x] >= 128) + (mm_snap[(h - 1) * w + x] >= 128);
        cnt += 2;
    }
    for (y = 1; y < h - 1; y++) {
        white += (mm_snap[y * w] >= 128) + (mm_snap[y * w + w - 1] >= 128);
        cnt += 2;
    }
    mm_def = white * 2 >= cnt ? 255 : 0;
    CopyMem(l->mask, mm_orig, n * sizeof(Tile *));
    mm_ovf = l->movf;
    mm_dx = mm_dy = 0;
    mm_layer = l;
}

/* Quellbereich (Schnappschuss + aussen) einheitlich? Wert oder -1 */
static LONG mm_uniform(LONG sx, LONG sy, LONG vw, LONG vh)
{
    LONG w = doc->w, h = doc->h, tx0, ty0, tx1, ty1, tx, ty, v = -2;
    if (!mm_suni)
        return -1;
    if (sx < 0 || sy < 0 || sx + vw > w || sy + vh > h) {
        if (mm_ovf)
            return -1;
        v = mm_def;             /* aussen: Grundwert */
        if (sx >= w || sy >= h || sx + vw <= 0 || sy + vh <= 0)
            return v;
    }
    tx0 = (sx < 0 ? 0 : sx) >> TILE_SHIFT;
    ty0 = (sy < 0 ? 0 : sy) >> TILE_SHIFT;
    tx1 = (sx + vw > w ? w - 1 : sx + vw - 1) >> TILE_SHIFT;
    ty1 = (sy + vh > h ? h - 1 : sy + vh - 1) >> TILE_SHIFT;
    for (ty = ty0; ty <= ty1; ty++)
        for (tx = tx0; tx <= tx1; tx++) {
            LONG u = mm_suni[ty * doc->tw + tx];
            if (u < 0 || (v != -2 && u != v))
                return -1;
            v = u;
        }
    return v;
}

static void mm_shift(LONG dx, LONG dy)
{
    LONG w = doc->w, h = doc->h, tx, ty, x, y;
    ULONG mdef = 0;
    Layer *l = mm_layer;
    if (!l)
        return;
    mdef = l->mask_black ? 0 : 255;
    for (ty = 0; ty < doc->th; ty++)
        for (tx = 0; tx < doc->tw; tx++) {
            LONG idx = ty * doc->tw + tx, x0 = tx << TILE_SHIFT, y0 = ty << TILE_SHIFT;
            LONG vw = w - x0 < TILE_SIZE ? w - x0 : TILE_SIZE, vh = h - y0 < TILE_SIZE ? h - y0 : TILE_SIZE;
            LONG uv = mm_uniform(x0 - dx, y0 - dy, vw, vh);
            Tile *t = l->mask[idx];
            BOOL own = mm_moved && t && t != mm_orig[idx];
            if (uv >= 0) {
                /* einheitlich: nur anfassen, wenn die Kachel jetzt anders aussieht */
                if (mm_cuni[idx] == uv)
                    continue;
                mm_cuni[idx] = (WORD)uv;
                if ((ULONG)uv == mdef) {
                    if (own)
                        FreeVec(t);
                    l->mask[idx] = NULL;    /* fehlende Kachel = Grundwert */
                } else {
                    ULONG p = 0xFF000000 | ((ULONG)uv * 0x010101), k;
                    if (!own) {
                        if (!(t = tile_new()))
                            continue;
                        l->mask[idx] = t;
                    }
                    for (k = 0; k < TILE_PIX; k++)
                        t->px[k] = p;
                }
                doc_mark_dirty(tx, ty);
                continue;
            }
            if (mm_cuni)
                mm_cuni[idx] = -1;
            if (!own) {
                if (!(t = tile_new()))
                    continue;
                l->mask[idx] = t;
            }
            for (y = 0; y < TILE_SIZE; y++) {
                LONG sy = y0 + y - dy, sx0 = x0 - dx;
                ULONG *o = t->px + (y << TILE_SHIFT);
                if (sy >= 0 && sy < h && sx0 >= 0 && sx0 + TILE_SIZE <= w) {
                    const UBYTE *r = mm_snap + sy * w + sx0;
                    for (x = 0; x < TILE_SIZE; x++)
                        o[x] = 0xFF000000 | ((ULONG)r[x] * 0x010101);
                    continue;
                }
                for (x = 0; x < TILE_SIZE; x++) {
                    LONG sx = sx0 + x;
                    ULONG v;
                    if (sx >= 0 && sy >= 0 && sx < w && sy < h)
                        v = mm_snap[sy * w + sx];
                    else {
                        ULONG p = mm_ovf ? ovf_get(mm_ovf, sx, sy) : 0;
                        v = p ? (p & 0xFF) : mm_def;    /* Ueberhang kommt zurueck */
                    }
                    o[x] = 0xFF000000 | (v * 0x010101);
                }
            }
            doc_mark_dirty(tx, ty);
        }
    mm_dx = dx;
    mm_dy = dy;
    mm_moved = TRUE;
}

/* abschliessen: Undo-Eintrag fuer die Maske (chain: mit dem vorigen zusammen) */
static void mm_end(BOOL chain)
{
    LONG i, n = ntiles();
    if (mm_layer && mm_moved) {
        UndoRec *u = undo_begin(mm_layer, "Move");
        Ovf *no;
        LONG x0 = 0, y0 = 0, x1 = doc->w, y1 = doc->h;
        if (u) {
            u->on_mask = TRUE;
            u->chain = chain;
        }
        /* was ueber den Rand geschoben wurde, bleibt als Ueberhang der Maske */
        if (mm_ovf) {
            if (mm_ovf->x < x0) x0 = mm_ovf->x;
            if (mm_ovf->y < y0) y0 = mm_ovf->y;
            if (mm_ovf->x + mm_ovf->w > x1) x1 = mm_ovf->x + mm_ovf->w;
            if (mm_ovf->y + mm_ovf->h > y1) y1 = mm_ovf->y + mm_ovf->h;
        }
        no = ovf_build(x0 + mm_dx, y0 + mm_dy, x1 + mm_dx, y1 + mm_dy, doc->w, doc->h, mm_shifted);
        if (u && (no || mm_ovf)) {
            u->has_ovf = TRUE;
            u->ovf = mm_ovf;    /* alter Ueberhang gehoert jetzt dem Undo */
            mm_layer->movf = no;
        } else if (no)
            FreeVec(no);
        for (i = 0; i < n; i++) {
            if (mm_layer->mask[i] == mm_orig[i])
                continue;       /* nicht ersetzt (kein Speicher): Original bleibt in der Maske */
            if (mm_layer->mask[i])
                tile_update_flag(doc, mm_layer->mask[i], i % doc->tw, i / doc->tw);
            if (u)
                undo_add(u, i, mm_orig[i]);
            else if (mm_orig[i])
                FreeVec(mm_orig[i]);
        }
        undo_commit(u);
    }
    if (mm_snap) FreeVec(mm_snap);
    if (mm_orig) FreeVec(mm_orig);
    if (mm_suni) FreeVec(mm_suni);
    mm_snap = NULL;
    mm_orig = NULL;
    mm_suni = mm_cuni = NULL;
    mm_layer = NULL;
    mm_ovf = NULL;
    mm_moved = FALSE;
}

static void layer_shift(LONG dx, LONG dy);

static ULONG pv_ovf_get(LONG x, LONG y)
{
    ULONG p = ovf_get(pv_real_ovf, x, y), g = mm_src(x, y);
    g = g ? (g & 0xFF) : mm_def;
    return (((((p >> 24) * g * 257 + 0x8080) >> 16)) << 24) | (p & 0xFFFFFF);
}

/* Vorschau einrichten (nach mm_begin, Originale in mv_orig); FALSE = geht nicht, normal weiter */
BOOL move_nopv;
ULONG mv_t[4];                  /* Messung (MOVEPERF) */                 /* Test (MOVEPERF ... NOPV): Vorschau aus */

static BOOL pv_begin(void)
{
    LONG i, n = ntiles(), cnt = 0, used = 0;
    Tile **mo;
    Layer *l = mv_layer;
    if (move_nopv || !mm_layer || mm_layer != l || !l->mask_on || fx_active(l->fx))
        return FALSE;
    if (mm_suni && !mm_ovf) {
        /* Maske ueberall weiss, wo Pixel sind: Vorschau braechte nichts, kostet nur */
        for (i = 0; i < n; i++)
            if (mv_orig[i] && mv_orig[i]->flag != TF_EMPTY && mm_suni[i] != 255)
                break;
        if (i == n)
            return FALSE;
    }
    for (i = 0; i < n; i++)
        if (mv_orig[i] && mv_orig[i]->flag != TF_EMPTY && !(mm_suni && mm_suni[i] == 0))
            cnt++;
    if (!(mo = AllocVec(n * sizeof(Tile *), MEMF_ANY | MEMF_CLEAR)))
        return FALSE;
    if (cnt && !(pv_pool = AllocVec(cnt * PV_STRIDE + 16, MEMF_ANY))) {
        FreeVec(mo);
        return FALSE;
    }
    for (i = 0; i < n; i++) {
        Tile *t = mv_orig[i], *c;
        LONG tx = i % doc->tw, ty = i / doc->tw, x0 = tx << TILE_SHIFT, y0 = ty << TILE_SHIFT, x, y;
        LONG vw = doc->w - x0 < TILE_SIZE ? doc->w - x0 : TILE_SIZE, vh = doc->h - y0 < TILE_SIZE ? doc->h - y0 : TILE_SIZE;
        if (!t || t->flag == TF_EMPTY)
            continue;
        if (mm_suni && mm_suni[i] == 0)
            continue;           /* ganz ausgeblendet: leer */
        c = (Tile *)((((ULONG)pv_pool + 15) & ~15UL) + used * PV_STRIDE);
        if (!mm_suni || mm_suni[i] != 255) {
            const ULONG *sp = t->px;
            for (y = 0; y < vh; y++) {
                const UBYTE *g = mm_snap + (y0 + y) * doc->w + x0;
                const ULONG *q0 = sp + (y << TILE_SHIFT);
                ULONG *q = c->px + (y << TILE_SHIFT);
                for (x = 0; x < vw; x++) {
                    ULONG p = q0[x], gv = g[x];
                    q[x] = gv == 255 ? p : gv ? ((((p >> 24) * gv * 257 + 0x8080) >> 16) << 24) | (p & 0xFFFFFF) : 0;
                }
                for (; x < TILE_SIZE; x++)
                    q[x] = 0;
            }
            for (y = vh; y < TILE_SIZE; y++)
                memset(c->px + (y << TILE_SHIFT), 0, TILE_SIZE * 4);
        } else
            CopyMemQuick((APTR)t->px, c->px, sizeof(t->px));
        tile_update_flag(doc, c, tx, ty);
        if (c->flag == TF_EMPTY)
            continue;
        used++;
        mo[i] = c;
    }
    pv_real_ovf = mv_ovf;
    pv_ovf = NULL;
    if (mv_ovf)
        pv_ovf = ovf_build(mv_ovf->x, mv_ovf->y, mv_ovf->x + mv_ovf->w, mv_ovf->y + mv_ovf->h,
                           doc->w, doc->h, pv_ovf_get);
    pv_real = mv_orig;
    mv_orig = mo;
    mv_ovf = pv_ovf;
    pv_mask_on = l->mask_on;
    l->mask_on = 0;             /* sieht gleich aus: die Pixel tragen die Maske schon */
    pv_on = TRUE;
    return TRUE;
}

/* Vorschau beenden: echte Originale zurueck, Ebene und Maske einmal exakt verschieben */
static void pv_end(void)
{
    if (!pv_on)
        return;
    FreeVec(mv_orig);           /* Kacheln liegen im Block */
    if (pv_pool)
        FreeVec(pv_pool);
    pv_pool = NULL;
    if (pv_ovf)
        FreeVec(pv_ovf);
    mv_orig = pv_real;
    mv_ovf = pv_real_ovf;
    pv_real = NULL;
    pv_ovf = pv_real_ovf = NULL;
    mv_layer->mask_on = pv_mask_on;
    pv_on = FALSE;
    if (mv_shifted) {
        mv_first = FALSE;
        layer_shift(cur_dx, cur_dy);    /* alle Kacheln: Vorgemerktes ist damit erledigt */
        mv_lag_any = FALSE;
        mm_shift(cur_dx, cur_dy);
    }
    doc_mark_all_dirty();
}

static void free_state(void)
{
    LONG i, n = ntiles();
    for (i = 0; i < n; i++) {
        if (mv_base && mv_base_own[i] && mv_base[i])
            FreeVec(mv_base[i]);
        if (mv_orig[i])
            FreeVec(mv_orig[i]);
    }
    FreeVec(mv_orig);
    if (mv_base) FreeVec(mv_base);
    if (mv_base_own) FreeVec(mv_base_own);
    if (mv_touched) FreeVec(mv_touched);
    if (fpx) FreeVec(fpx);
    if (fsel) FreeVec(fsel);
    mv_orig = mv_base = NULL;
    mv_base_own = mv_touched = NULL;
    fpx = NULL;
    fsel = NULL;
    mv_active = FALSE;
    doc_defer_hidden = FALSE;
    if (mv_lag)
        FreeVec(mv_lag);
    mv_lag = NULL;
    mv_lag_any = FALSE;
}

void move_begin(void)
{
    LONG i, n = ntiles(), x, y;
    if (mv_active)
        return;
    if (doc->hassel && (doc->selx1 <= doc->selx0 || doc->sely1 <= doc->sely0)) {
        status_message("The selected area is empty");
        return;
    }
    mv_group = FALSE;
    mm_only = FALSE;
    {
        Layer *al = doc->layers[doc->active];
        if (al->mask && al->mask_unlink && doc->edit_mask && !doc->hassel && doc_picked_one()) {
            /* Kette aus, Maske aktiv: nur die Maske */
            mm_begin(al);
            if (mm_layer) {
                mm_only = TRUE;
                mv_active = TRUE;
                cur_dx = cur_dy = 0;
            }
            return;
        }
    }
    {
    LONG pk[MAX_LAYERS], np = doc_picked(pk), low = doc->nlayers, q;
    if (np > 1 || doc->layers[doc->active]->kind == LK_GROUP) {
        /* Gruppe oder mehrere ausgewaehlte Ebenen: alle Pixelebenen darin */
        LONG k;
        if (doc->hassel) {
            status_message("Select a layer to move selected pixels");
            return;
        }
        nslot = 0;
        for (q = 0; q < np; q++)
        for (k = pk[q] - layer_block(pk[q]) + 1; k <= pk[q]; k++) {
            Layer *l = doc->layers[k];
            if (k < low)
                low = k;
            if (l->kind != LK_PIXEL || (l->lock & LOCK_POS))
                continue;
            slot[nslot].l = l;
            slot[nslot].ovf = l->ovf;
            slot[nslot].orig = AllocVec(n * sizeof(Tile *), MEMF_ANY | MEMF_CLEAR);
            slot[nslot].touched = AllocVec(n, MEMF_ANY | MEMF_CLEAR);
            nslot++;
            if (!slot[nslot - 1].orig || !slot[nslot - 1].touched)
                goto gfail;
            /* Originale uebernehmen (nur gelesen), Ebene wird beim Verschieben neu gefuellt */
            for (i = 0; i < n; i++)
                if (l->tiles[i]) {
                    slot[nslot - 1].orig[i] = l->tiles[i];
                    slot[nslot - 1].touched[i] = 1;
                    l->tiles[i] = NULL;
                }
        }
        if (!nslot)
            return;
        mv_hi = 0;
        for (q = 0; q < np; q++)
            if (pk[q] > mv_hi)
                mv_hi = pk[q];
        mv_group = TRUE;
        mv_stolen = TRUE;
        mv_shifted = FALSE;
        mv_float = FALSE;
        mv_text_undo = NULL;
        cur_dx = cur_dy = 0;
        mv_active = TRUE;
        doc_cache_below(low);
        if (np == 1 && !doc->layers[doc->active]->mask_unlink)
            mm_begin(doc->layers[doc->active]);     /* Gruppenmaske */
        return;
gfail:
        while (nslot-- > 0) {
            use_slot(nslot);
            if (mv_orig) {
                for (i = 0; i < n; i++)
                    if (mv_orig[i])
                        mv_layer->tiles[i] = mv_orig[i];    /* uebernommene zurueck */
                FreeVec(mv_orig);
            }
            if (mv_touched)
                FreeVec(mv_touched);
        }
        nslot = 0;
        mv_orig = NULL;
        mv_touched = NULL;
        status_message("Not enough memory");
        return;
    }
    }
    mv_layer = doc->layers[doc->active];
    mv_float = doc->hassel;
    mv_text_undo = NULL;
    if (mv_layer->text || mv_layer->smart) {
        if (mv_float)
            doc_rasterize_text(mv_layer);   /* Teil eines Textes / Smart-Objekts: wird zu Pixeln */
        else
            mv_text_undo = undo_begin_struct("Move");
    }
    cur_dx = cur_dy = 0;
    mv_ovf = mv_layer->ovf;
    mv_orig = AllocVec(n * sizeof(Tile *), MEMF_ANY | MEMF_CLEAR);
    mv_touched = AllocVec(n, MEMF_ANY | MEMF_CLEAR);
    if (!mv_orig || !mv_touched)
        goto fail;
    mv_stolen = !mv_float;
    mv_shifted = FALSE;
    for (i = 0; i < n; i++)
        if (mv_layer->tiles[i]) {
            if (mv_stolen) {
                /* nur gelesen: uebernehmen statt kopieren (spart 8 MB bei 1080p) */
                mv_orig[i] = mv_layer->tiles[i];
                mv_touched[i] = 1;
                mv_layer->tiles[i] = NULL;
            } else if (!(mv_orig[i] = tile_clone(mv_layer->tiles[i])))
                goto fail;
        }
    mv_active = TRUE;
    mv_hi = doc->active;
    mv_t[0] = now_us();
    doc_cache_below(doc->active);
    mv_t[1] = now_us();
    if (!mv_float && !mv_layer->mask_unlink) {
        mm_begin(mv_layer);
        mv_t[2] = now_us();
        pv_begin();
        mv_t[3] = now_us();
    }

    if (mv_float) {
        fx0 = doc->selx0; fy0 = doc->sely0;
        fw = doc->selx1 - fx0; fh = doc->sely1 - fy0;
        mv_base = AllocVec(n * sizeof(Tile *), MEMF_ANY | MEMF_CLEAR);
        mv_base_own = AllocVec(n, MEMF_ANY | MEMF_CLEAR);
        fpx = AllocVec(fw * fh * 4, MEMF_ANY);
        fsel = AllocVec(fw * fh, MEMF_ANY);
        if (!mv_base || !mv_base_own || !fpx || !fsel)
            goto fail;
        for (i = 0; i < n; i++)
            mv_base[i] = mv_orig[i];
        /* schwebende Pixel herausloesen, Loch in mv_base stanzen */
        for (y = 0; y < fh; y++) {
            const UBYTE *s = doc->sel + (fy0 + y) * doc->w + fx0;
            memcpy(fsel + y * fw, s, fw);
            for (x = 0; x < fw; x++) {
                LONG gx = fx0 + x, gy = fy0 + y;
                LONG idx = (gy >> TILE_SHIFT) * doc->tw + (gx >> TILE_SHIFT);
                ULONG p = layer_get(mv_layer, gx, gy), a = p >> 24, sa = s[x];
                fpx[y * fw + x] = (((a * sa * 257 + 0x8080) >> 16) << 24) | (p & 0xFFFFFF);
                if (!sa || !a)
                    continue;
                if (!mv_base_own[idx]) {
                    if (!(mv_base[idx] = tile_clone(mv_orig[idx]))) {
                        mv_base[idx] = mv_orig[idx];
                        continue;
                    }
                    mv_base_own[idx] = 1;
                }
                {
                    ULONG *q = &mv_base[idx]->px[((gy & TILE_MASK) << TILE_SHIFT) | (gx & TILE_MASK)];
                    *q = ((((*q >> 24) * (255 - sa) * 257 + 0x8080) >> 16) << 24) | (*q & 0xFFFFFF);
                }
            }
        }
    }
    return;
fail:
    doc_cache_drop();
    if (mv_orig)
        free_state();
    else if (mv_touched)
        FreeVec(mv_touched);
    mv_orig = NULL;
    mv_touched = NULL;
    mv_active = FALSE;
    if (mv_text_undo) {
        undo_discard(mv_text_undo);
        mv_text_undo = NULL;
    }
}

/* Kacheln im Rechteck (Dokumentkoordinaten) aus mv_base + Schwebe neu bauen */
static void rebuild_float_rect(LONG x0, LONG y0, LONG x1, LONG y1, LONG dx, LONG dy)
{
    LONG tx, ty, x, y;
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > doc->w) x1 = doc->w;
    if (y1 > doc->h) y1 = doc->h;
    if (x0 >= x1 || y0 >= y1)
        return;
    for (ty = y0 >> TILE_SHIFT; ty <= (y1 - 1) >> TILE_SHIFT; ty++)
        for (tx = x0 >> TILE_SHIFT; tx <= (x1 - 1) >> TILE_SHIFT; tx++) {
            LONG idx = ty * doc->tw + tx;
            LONG ox0 = tx << TILE_SHIFT, oy0 = ty << TILE_SHIFT;
            Tile *t = dest_tile(idx);
            if (!t)
                continue;
            if (mv_base[idx])
                memcpy(t->px, mv_base[idx]->px, sizeof(t->px));
            else
                memset(t->px, 0, sizeof(t->px));
            /* Schwebe an neuer Stelle darueberlegen */
            for (y = 0; y < TILE_SIZE; y++) {
                LONG fy = oy0 + y - fy0 - dy;
                if (fy < 0 || fy >= fh || oy0 + y >= doc->h)
                    continue;
                for (x = 0; x < TILE_SIZE; x++) {
                    LONG fx = ox0 + x - fx0 - dx;
                    if (fx < 0 || fx >= fw || ox0 + x >= doc->w)
                        continue;
                    t->px[(y << TILE_SHIFT) | x] = over(t->px[(y << TILE_SHIFT) | x], fpx[fy * fw + fx]);
                }
            }
            finish_tile(idx);
        }
}

static void move_selection_mask(LONG odx, LONG ody, LONG dx, LONG dy)
{
    LONG x, y;
    /* alte Lage loeschen, neue schreiben */
    for (y = 0; y < fh; y++) {
        LONG gy = fy0 + ody + y;
        if (gy < 0 || gy >= doc->h)
            continue;
        for (x = 0; x < fw; x++) {
            LONG gx = fx0 + odx + x;
            if (gx >= 0 && gx < doc->w)
                doc->sel[gy * doc->w + gx] = 0;
        }
    }
    for (y = 0; y < fh; y++) {
        LONG gy = fy0 + dy + y;
        if (gy < 0 || gy >= doc->h)
            continue;
        for (x = 0; x < fw; x++) {
            LONG gx = fx0 + dx + x;
            if (gx >= 0 && gx < doc->w)
                doc->sel[gy * doc->w + gx] = fsel[y * fw + x];
        }
    }
    sel_update_bounds();
}

void move_update(LONG dx, LONG dy)
{
    if (!mv_active || (dx == cur_dx && dy == cur_dy))
        return;
    if (mm_only) {
        cur_dx = dx;
        cur_dy = dy;
        mm_shift(dx, dy);
        return;
    }
    if (mm_layer && !pv_on)
        mm_shift(dx, dy);
    if (mv_float) {
        LONG odx = cur_dx, ody = cur_dy;
        /* alte und neue Lage der Schwebe neu aufbauen */
        rebuild_float_rect(fx0 + odx, fy0 + ody, fx0 + odx + fw, fy0 + ody + fh, dx, dy);
        rebuild_float_rect(fx0 + dx, fy0 + dy, fx0 + dx + fw, fy0 + dy + fh, dx, dy);
        cur_dx = dx;
        cur_dy = dy;
        move_selection_mask(odx, ody, dx, dy);
        view_ants_rebuild();
        return;
    }
    /* ab dem zweiten Schritt (Ziehen): Ebenen darueber einmal vorberechnen, wenn moeglich;
     * unsichtbare Kacheln erst am Ende zusammensetzen */
    if (mv_shifted && !doc->acache)
        doc_cache_above(mv_hi);
    if (mv_shifted)
        doc_defer_hidden = TRUE;
    cur_dx = dx;
    cur_dy = dy;
    mv_first = !mv_shifted;
    mv_shifted = TRUE;
    if (mv_group) {
        LONG k;
        for (k = 0; k < nslot; k++) {
            use_slot(k);
            layer_shift(dx, dy);
        }
        return;
    }
    layer_shift(dx, dy);
}

/* aktuelle Ebene (mv_layer) aus den Originalen um dx/dy versetzt neu aufbauen */
/* Quellbereich (Originale + Ueberhang) leer? Dann bleibt die Kachel leer */
static BOOL src_empty(LONG sx, LONG sy, LONG w, LONG h)
{
    LONG tx0, ty0, tx1, ty1, tx, ty;
    if (mv_ovf && sx < mv_ovf->x + mv_ovf->w && sx + w > mv_ovf->x &&
        sy < mv_ovf->y + mv_ovf->h && sy + h > mv_ovf->y)
        return FALSE;
    if (sx >= doc->w || sy >= doc->h || sx + w <= 0 || sy + h <= 0)
        return TRUE;
    tx0 = sx < 0 ? 0 : sx >> TILE_SHIFT;
    ty0 = sy < 0 ? 0 : sy >> TILE_SHIFT;
    tx1 = (sx + w - 1 >= doc->w ? doc->w - 1 : sx + w - 1) >> TILE_SHIFT;
    ty1 = (sy + h - 1 >= doc->h ? doc->h - 1 : sy + h - 1) >> TILE_SHIFT;
    for (ty = ty0; ty <= ty1; ty++)
        for (tx = tx0; tx <= tx1; tx++) {
            Tile *t = mv_orig[ty * doc->tw + tx];
            if (t && t->flag != TF_EMPTY)
                return FALSE;
        }
    return TRUE;
}

/* Beim Ziehen (eine Ebene, keine Schwebe) Kacheln ausserhalb des Fensters nicht neu
 * aufbauen, nur vormerken; lag_catchup holt sie am Ende nach (layer_shift rechnet immer
 * vom Original aus, Auslassen ist also verlustfrei) */

/* only != NULL: nur diese Kacheln (Nachholen) */
static void layer_shift_ex(LONG dx, LONG dy, const UBYTE *only)
{
    LONG i, n, y, v[4];
    BOOL lag = doc_defer_hidden && !mv_group && !mv_float && !only;
    n = ntiles();
    if (lag) {
        if (!mv_lag)
            mv_lag = AllocVec(n, MEMF_ANY | MEMF_CLEAR);
        if (mv_lag)
            doc_vis_tiles(v);
        else
            lag = FALSE;
    }
    for (i = 0; i < n; i++) {
        LONG tx = i % doc->tw, ty = i / doc->tw;
        LONG x0 = tx << TILE_SHIFT, y0 = ty << TILE_SHIFT;
        LONG vw = doc->w - x0, vh = doc->h - y0;
        Tile *t;
        if (only && !only[i])
            continue;
        if (lag) {
            if (tx < v[0] || tx > v[2] || ty < v[1] || ty > v[3]) {
                mv_lag[i] = 1;
                mv_lag_any = TRUE;
                continue;
            }
            mv_lag[i] = 0;
        }
        if (vw > TILE_SIZE) vw = TILE_SIZE;
        if (vh > TILE_SIZE) vh = TILE_SIZE;
        if (src_empty(x0 - dx, y0 - dy, vw, vh)) {
            /* bleibt leer: nur aufraeumen, wenn vorher etwas da war */
            if ((t = mv_layer->tiles[i])) {
                FreeVec(t);
                mv_layer->tiles[i] = NULL;
                mv_touched[i] = 1;
                doc_mark_dirty(tx, ty);
            } else if (mv_first && mv_orig[i])
                doc_mark_dirty(tx, ty);     /* Original stand hier, jetzt leer */
            continue;
        }
        if (!(t = dest_tile(i)))
            continue;
        for (y = 0; y < vh; y++) {
            fetch_row(mv_orig, x0 - dx, y0 + y - dy, vw, t->px + (y << TILE_SHIFT));
            fetch_ovf(x0 - dx, y0 + y - dy, vw, t->px + (y << TILE_SHIFT));
        }
        finish_tile(i);
    }
}

static void layer_shift(LONG dx, LONG dy)
{
    layer_shift_ex(dx, dy, NULL);
}

/* vorgemerkte Kacheln auf die Endlage bringen (Fenster spielt keine Rolle mehr) */
static void lag_catchup(void)
{
    LONG i, n = ntiles();
    UBYTE *keep = mv_lag;
    if (!mv_lag_any || !mv_lag)
        return;
    doc_defer_hidden = FALSE;
    mv_lag = NULL;
    layer_shift_ex(cur_dx, cur_dy, keep);
    for (i = 0; i < n; i++)
        if (keep[i])
            doc_mark_dirty(i % doc->tw, i / doc->tw);
    FreeVec(keep);
    mv_lag_any = FALSE;
}

static void end_layer(UndoRec *u);

/* Originale unveraendert zuruecklegen (Klick ohne Ziehen) */
static void restore_stolen(void)
{
    LONG i, n = ntiles();
    for (i = 0; i < n; i++) {
        if (mv_layer->tiles[i])
            FreeVec(mv_layer->tiles[i]);
        mv_layer->tiles[i] = mv_orig[i];
        mv_orig[i] = NULL;
        mv_touched[i] = 0;
    }
}

void move_end(void)
{
    UndoRec *u;
    doc_defer_hidden = FALSE;
    if (!mv_active)
        return;
    if (doc->acache)
        doc_mark_all_dirty();   /* einmal exakt neu rechnen (Zwischenspeicher rundet anders) */
    doc_cache_drop();
    if (mm_only) {
        mm_end(FALSE);
        mm_only = FALSE;
        mv_active = FALSE;
        return;
    }
    pv_end();
    lag_catchup();
    if (mv_stolen && !mv_shifted) {
        mm_end(FALSE);          /* nicht bewegt: nichts zu tun */
        LONG k;
        if (mv_group)
            for (k = 0; k < nslot; k++) {
                use_slot(k);
                restore_stolen();
                free_state();
            }
        else {
            if (mv_text_undo) {
                undo_discard(mv_text_undo);
                mv_text_undo = NULL;
            }
            restore_stolen();
            free_state();
        }
        nslot = 0;
        mv_group = FALSE;
        mv_stolen = FALSE;
        return;
    }
    mv_stolen = FALSE;
    if (mv_group) {
        /* Textpositionen (Struktur-Eintrag), dann je Ebene ein verketteter Eintrag */
        UndoRec *st = undo_begin_struct("Move");
        BOOL any;
        LONG k;
        for (k = 0; k < nslot; k++) {
            TextInfo *t = slot[k].l->text;
            if (slot[k].l->smart) {
                slot[k].l->sm[2] += cur_dx;
                slot[k].l->sm[5] += cur_dy;
            }
            if (t && (cur_dx || cur_dy)) {
                t->x += cur_dx; t->y += cur_dy;
                t->bx0 += cur_dx; t->bx1 += cur_dx;
                t->by0 += cur_dy; t->by1 += cur_dy;
            }
        }
        undo_commit(st);
        any = st && doc->ucur == st;
        for (k = 0; k < nslot; k++) {
            use_slot(k);
            u = undo_begin(mv_layer, "Move");
            if (u)
                u->chain = any;
            end_layer(u);
            if (u && doc->ucur == u)
                any = TRUE;
            free_state();
        }
        mm_end(any);
        nslot = 0;
        mv_group = FALSE;
        return;
    }
    if (mv_text_undo) {
        /* Textebene: Grundlinie mitverschieben, Kacheln und Text in einem Eintrag */
        u = mv_text_undo;
        u->layer = mv_layer;
        if (mv_layer->text) {
            mv_layer->text->x += cur_dx;
            mv_layer->text->y += cur_dy;
            mv_layer->text->bx0 += cur_dx; mv_layer->text->bx1 += cur_dx;
            mv_layer->text->by0 += cur_dy; mv_layer->text->by1 += cur_dy;
        }
        if (mv_layer->smart) {      /* Smart-Objekt: Abbildung mitverschieben */
            mv_layer->sm[2] += cur_dx;
            mv_layer->sm[5] += cur_dy;
        }
        mv_text_undo = NULL;
    } else
        u = undo_begin(mv_layer, "Move");
    {
        UndoRec *before = doc->ucur;
        end_layer(u);
        free_state();
        mm_end(doc->ucur != before);    /* Maske im selben Schritt wie die Pixel */
    }
}

/* Ueberhang und Original-Kacheln der aktuellen Ebene ins Undo u, dann abschliessen */
static void end_layer(UndoRec *u)
{
    LONG i, n = ntiles();
    if (u)
        u->no_alock = TRUE;     /* wie Photoshop: gesperrte Transparenz verhindert kein Verschieben */
    /* ganze Ebene verschoben: was ueber den Rand ragt, bleibt im Ueberhang */
    if (!mv_float && (cur_dx || cur_dy)) {
        LONG x0 = 0, y0 = 0, x1 = doc->w, y1 = doc->h;
        Ovf *no;
        if (mv_ovf) {
            if (mv_ovf->x < x0) x0 = mv_ovf->x;
            if (mv_ovf->y < y0) y0 = mv_ovf->y;
            if (mv_ovf->x + mv_ovf->w > x1) x1 = mv_ovf->x + mv_ovf->w;
            if (mv_ovf->y + mv_ovf->h > y1) y1 = mv_ovf->y + mv_ovf->h;
        }
        no = ovf_build(x0 + cur_dx, y0 + cur_dy, x1 + cur_dx, y1 + cur_dy, doc->w, doc->h, shifted_get);
        if (u && (no || mv_ovf)) {
            u->has_ovf = TRUE;
            u->ovf = mv_ovf;    /* alter Ueberhang gehoert jetzt dem Undo */
            mv_layer->ovf = no;
        } else if (no)
            FreeVec(no);
    }
    mv_ovf = NULL;
    for (i = 0; i < n; i++)
        if (mv_touched[i] && (mv_orig[i] || mv_layer->tiles[i])) {
            undo_add(u, i, mv_orig[i]);
            mv_orig[i] = NULL;  /* gehoert jetzt dem Undo */
        }
    undo_commit(u);
}

void move_nudge(LONG dx, LONG dy)
{
    move_begin();
    move_update(dx, dy);
    move_end();
}

/* Umriss einer Ebene bzw. Gruppe (alle Pixelebenen darin) */
static BOOL block_bounds(LONG k, LONG *b)
{
    LONG j, ok = FALSE, c[4];
    for (j = k - layer_block(k) + 1; j <= k; j++) {
        Layer *l = doc->layers[j];
        if (l->kind != LK_PIXEL || !layer_bounds(l, &c[0], &c[1], &c[2], &c[3]))
            continue;
        if (!ok) {
            b[0] = c[0]; b[1] = c[1]; b[2] = c[2]; b[3] = c[3];
            ok = TRUE;
        } else {
            if (c[0] < b[0]) b[0] = c[0];
            if (c[1] < b[1]) b[1] = c[1];
            if (c[2] > b[2]) b[2] = c[2];
            if (c[3] > b[3]) b[3] = c[3];
        }
    }
    return ok;
}

/* Lage einer Kante/Mitte (doppelt, damit Mitten ganzzahlig bleiben) */
static LONG edge2(const LONG *b, LONG what)
{
    switch (what) {
    case 0: return 2 * b[1];
    case 1: return b[1] + b[3];
    case 2: return 2 * b[3];
    case 3: return 2 * b[0];
    case 4: return b[0] + b[2];
    default: return 2 * b[2];
    }
}

/* Layer > Align / Distribute: ausgewaehlte Ebenen an der Auswahl, sonst an ihrem
 * gemeinsamen Umriss (eine Ebene: an der Arbeitsflaeche) ausrichten bzw. gleichmaessig verteilen */
void layers_align(LONG what, BOOL distribute)
{
    LONG pk[MAX_LAYERS], np = doc_picked(pk), n = 0, k, ref[4], act = doc->active;
    static LONG idx[MAX_LAYERS], bb[MAX_LAYERS][4], pos[MAX_LAYERS], shift[MAX_LAYERS];
    static UBYTE pick[MAX_LAYERS];
    BOOL hs = doc->hassel, vert = what < 3;
    UndoRec *before = doc->ucur;
    for (k = 0; k < np; k++) {
        Layer *l = doc->layers[pk[k]];
        if ((l->lock & LOCK_POS) || !block_bounds(pk[k], bb[n]))
            continue;
        idx[n++] = pk[k];
    }
    if (!n || (distribute && n < 3)) {
        status_message(distribute ? "Select at least 3 layers with pixels to distribute"
                                  : "No layer with pixels to align");
        return;
    }
    if (hs && !distribute) {
        ref[0] = doc->selx0; ref[1] = doc->sely0; ref[2] = doc->selx1; ref[3] = doc->sely1;
    } else if (n > 1) {
        ref[0] = bb[0][0]; ref[1] = bb[0][1]; ref[2] = bb[0][2]; ref[3] = bb[0][3];
        for (k = 1; k < n; k++) {
            if (bb[k][0] < ref[0]) ref[0] = bb[k][0];
            if (bb[k][1] < ref[1]) ref[1] = bb[k][1];
            if (bb[k][2] > ref[2]) ref[2] = bb[k][2];
            if (bb[k][3] > ref[3]) ref[3] = bb[k][3];
        }
    } else {
        ref[0] = 0; ref[1] = 0; ref[2] = doc->w; ref[3] = doc->h;
    }
    if (distribute) {
        /* nach Lage sortieren; erste und letzte bleiben, die anderen gleiche Abstaende */
        LONG i, j, lo, hi;
        for (k = 0; k < n; k++)
            pos[k] = k;
        for (i = 1; i < n; i++)
            for (j = i; j > 0 && edge2(bb[pos[j - 1]], what) > edge2(bb[pos[j]], what); j--) {
                LONG t = pos[j]; pos[j] = pos[j - 1]; pos[j - 1] = t;
            }
        lo = edge2(bb[pos[0]], what);
        hi = edge2(bb[pos[n - 1]], what);
        for (k = 0; k < n; k++)
            shift[pos[k]] = k == 0 || k == n - 1 ? 0 : lo + (hi - lo) * k / (n - 1) - edge2(bb[pos[k]], what);
    }
    /* Ebenen einzeln verschieben: Auswahl und Mehrfachauswahl kurz aus */
    for (k = 0; k < doc->nlayers; k++) {
        pick[k] = doc->layers[k]->picked;
        doc->layers[k]->picked = 0;
    }
    doc->hassel = FALSE;
    for (k = 0; k < n; k++) {
        LONG d, dx = 0, dy = 0;
        UndoRec *u0 = doc->ucur;
        d = distribute ? shift[k] : edge2(ref, what) - edge2(bb[k], what);
        d = d >= 0 ? d / 2 : -((1 - d) / 2);     /* halbe Pixel abrunden */
        if (vert)
            dy = d;
        else
            dx = d;
        if (!dx && !dy)
            continue;
        doc->active = idx[k];
        move_nudge(dx, dy);
        if (doc->ucur != u0 && doc->ucur) {
            /* erster neuer Eintrag: an den vorherigen haengen bzw. benennen */
            UndoRec *e = doc->ucur;
            while (e->prev && e->prev != u0)
                e = e->prev;
            if (u0 != before)
                e->chain = TRUE;
            else
                strcpy(e->name, distribute ? "Distribute" : "Align");
        }
    }
    doc->hassel = hs;
    doc->active = act;
    for (k = 0; k < doc->nlayers; k++)
        doc->layers[k]->picked = pick[k];
}
