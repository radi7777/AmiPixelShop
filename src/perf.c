/*
 * perf.c - "AmiPixelShop PERF": typische Ablaeufe auf 1920x1080 messen
 *
 * Laeuft mit echtem Bildschirm, schreibt die Zeiten nach RAM:perf.txt.
 */
#include <exec/types.h>
#include <exec/memory.h>
#include <proto/exec.h>
#include <proto/dos.h>
#include <string.h>
#include <stdio.h>
#include "apx.h"

ULONG filter_perf(LONG cmd);

static BPTR pf;

static void out(const char *name, ULONG us, LONG n)
{
    char buf[100];
    if (n > 1)
        sprintf(buf, "%-34s %6ld.%ld ms  (je Schritt, %ld Schritte)\n", name,
                (long)(us / n / 1000), (long)(us / n / 100 % 10), (long)n);
    else
        sprintf(buf, "%-34s %6ld.%ld ms\n", name, (long)(us / 1000), (long)(us / 100 % 10));
    if (pf)
        Write(pf, buf, strlen(buf));
}

/* Ebene mit Inhalt fuellen: fn(x, y) liefert ARGB straight */
static void fill_layer(Layer *l, ULONG (*fn)(LONG x, LONG y))
{
    LONG tx, ty, x, y;
    for (ty = 0; ty < doc->th; ty++)
        for (tx = 0; tx < doc->tw; tx++) {
            Tile *t = l->tiles[ty * doc->tw + tx];
            if (!t && !(t = l->tiles[ty * doc->tw + tx] = tile_new()))
                continue;
            for (y = 0; y < TILE_SIZE; y++)
                for (x = 0; x < TILE_SIZE; x++) {
                    LONG gx = (tx << TILE_SHIFT) + x, gy = (ty << TILE_SHIFT) + y;
                    t->px[(y << TILE_SHIFT) | x] = gx < doc->w && gy < doc->h ? fn(gx, gy) : 0;
                }
            tile_update_flag(doc, t, tx, ty);
            if (t->flag == TF_EMPTY) {
                FreeVec(t);
                l->tiles[ty * doc->tw + tx] = NULL;
            }
        }
}

static ULONG seed = 1;
static ULONG photo(LONG x, LONG y)
{
    ULONG n;
    seed = seed * 1103515245 + 12345;
    n = (seed >> 16) & 15;
    return 0xFF000000 | (((x * 255 / 1920 + n) & 0xFF) << 16) | (((y * 255 / 1080 + n) & 0xFF) << 8) |
           (((x + y) / 12 + n) & 0xFF);
}
static ULONG blobs(LONG x, LONG y)
{
    LONG dx = (x % 400) - 200, dy = (y % 300) - 150;
    return dx * dx + dy * dy < 120 * 120 ? 0xB0E04020 : 0;
}
static ULONG band(LONG x, LONG y)
{
    return y > 400 && y < 700 ? 0x80305080 : 0;
}

void perf_run(void)
{
    Doc *d = doc_new(1920, 1080, DOC_WHITE);
    Layer *l1, *l2;
    ULONG t;
    LONG i;
    if (!d || !doc_open(d))
        return;
    pf = Open("RAM:perf.txt", MODE_NEWFILE);
    ui_draw_all();
    /* Hintergrund wie ein Foto, zwei Ebenen darueber (eine Multiplizieren) */
    fill_layer(doc->layers[0], photo);
    l1 = doc->layers[1];
    fill_layer(l1, blobs);
    doc_add_layer();
    l2 = doc->layers[doc->active];
    fill_layer(l2, band);
    l2->mode = BM_MULTIPLY;

    l1->visible = l2->visible = FALSE;
    doc_mark_all_dirty();
    t = now_us();
    doc_process_dirty();
    out("Komposit nur Hintergrund (deckend)", now_us() - t, 1);
    l1->visible = TRUE;
    doc_mark_all_dirty();
    t = now_us();
    doc_process_dirty();
    out("Komposit + Normal-Ebene (Kreise)", now_us() - t, 1);
    l1->visible = FALSE;
    l2->visible = TRUE;
    doc_mark_all_dirty();
    t = now_us();
    doc_process_dirty();
    out("Komposit + Multiply-Ebene (Band)", now_us() - t, 1);
    l1->visible = TRUE;
    doc_mark_all_dirty();
    t = now_us();
    doc_process_dirty();
    out("Komposit komplett (3 Ebenen)", now_us() - t, 1);

    view_set_zoom(1.0f, cvx + cvw / 2, cvy + cvh / 2);
    view_inval_all();
    t = now_us();
    view_flush();
    out("Anzeige 100% komplett", now_us() - t, 1);

    view_fit();
    view_inval_all();
    t = now_us();
    view_flush();
    out("Anzeige Fit komplett", now_us() - t, 1);

    t = now_us();
    for (i = 0; i < 10; i++) {
        view_pan(20, 10);
        view_flush();
    }
    out("Pan (Fit)", now_us() - t, 10);

    /* Pinselstrich interaktiv: je Schritt Tupfer + Komposit + Anzeige */
    doc->active = 1;
    brush_size = 60;
    brush_rebuild();
    t = now_us();
    stroke_begin(200.0f, 200.0f, FALSE);
    for (i = 1; i <= 40; i++) {
        stroke_to(200.0f + i * 30.0f, 200.0f + i * 12.0f);
        doc_process_dirty();
        view_flush();
    }
    out("Pinsel 60px (Tupfer+Komposit+Anzeige)", now_us() - t, 40);
    t = now_us();
    stroke_end();
    out("Pinsel Strichende (Undo)", now_us() - t, 1);

    /* Ebene ziehen: Teile einzeln */
    doc->active = 2;
    t = now_us();
    move_begin();
    out("  Ziehen Start (Kopien+Unterbau)", now_us() - t, 1);
    {
        ULONG tu = 0, tc = 0, td = 0, t0;
        for (i = 1; i <= 10; i++) {
            t0 = now_us();
            move_update(i * 7, i * 4);
            tu += now_us() - t0;
            t0 = now_us();
            doc_process_dirty();
            tc += now_us() - t0;
            t0 = now_us();
            view_flush();
            td += now_us() - t0;
        }
        out("  Ziehen: Ebene neu aufbauen", tu, 10);
        out("  Ziehen: Komposit", tc, 10);
        out("  Ziehen: Anzeige", td, 10);
        out("Ebene ziehen (Neuaufbau+Komposit+Anz.)", tu + tc + td, 10);
    }
    t = now_us();
    move_end();
    out("Ebene ziehen Ende", now_us() - t, 1);

    /* dasselbe mit Ebenenmaske (Kreis schwarz, Rest weiss) */
    doc->active = 1;
    doc_mask_add(MASK_REVEAL_ALL);
    doc->edit_mask = FALSE;
    if (l1->mask) {
        LONG tx, ty, x, y;
        for (ty = 0; ty < doc->th; ty++)
            for (tx = 0; tx < doc->tw; tx++)
                for (y = 0; y < TILE_SIZE; y++)
                    for (x = 0; x < TILE_SIZE; x++) {
                        LONG gx = (tx << TILE_SHIFT) + x - 700, gy = (ty << TILE_SHIFT) + y - 500;
                        if (gx * gx + gy * gy < 250 * 250) {
                            Tile *m = l1->mask[ty * doc->tw + tx];
                            if (!m && !(m = l1->mask[ty * doc->tw + tx] = tile_new_gray(255)))
                                continue;
                            m->px[(y << TILE_SHIFT) | x] = 0xFF000000;
                        }
                    }
        doc_mark_all_dirty();
        doc_process_dirty();
        t = now_us();
        move_begin();
        out("  Ziehen mit Maske Start", now_us() - t, 1);
        {
            ULONG tu = 0, tc = 0, td = 0, t0;
            for (i = 1; i <= 10; i++) {
                t0 = now_us();
                move_update(i * 7, i * 4);
                tu += now_us() - t0;
                t0 = now_us();
                doc_process_dirty();
                tc += now_us() - t0;
                t0 = now_us();
                view_flush();
                td += now_us() - t0;
            }
            out("  Ziehen mit Maske: Neuaufbau", tu, 10);
            out("  Ziehen mit Maske: Komposit", tc, 10);
            out("  Ziehen mit Maske: Anzeige", td, 10);
            out("Ebene mit Maske ziehen (gesamt)", tu + tc + td, 10);
        }
        t = now_us();
        move_end();
        out("Ebene mit Maske ziehen Ende", now_us() - t, 1);
    }

    doc->active = 0;
    out("Filter Invert (Hintergrund)", filter_perf(CMD_ADJ_INVERT), 1);
    out("Filter Gaussian Blur 2px", filter_perf(CMD_FLT_GAUSS), 1);
    out("Filter Hue/Saturation (0)", filter_perf(CMD_ADJ_HUESAT), 1);
    t = now_us();
    doc_process_dirty();
    out("  danach Komposit", now_us() - t, 1);

    /* Korrekturebene Farbton */
    doc->active = doc->nlayers - 1;
    if (doc_new_adjust(CMD_ADJ_INVERT, NULL)) {
        Layer *a = doc->layers[doc->active];
        a->adj->cmd = CMD_ADJ_HUESAT;
        a->adj->v[0] = 40;
        doc_mark_all_dirty();
        t = now_us();
        doc_process_dirty();
        out("Komposit mit Hue/Sat-Korrekturebene", now_us() - t, 1);
        a->adj->cmd = CMD_ADJ_CURVES;
        doc_mark_all_dirty();
        t = now_us();
        doc_process_dirty();
        out("Komposit mit Curves-Korrekturebene", now_us() - t, 1);
    }

    /* Auswahl und Ameisen */
    t = now_us();
    sel_ellipse(100.0f, 100.0f, 1800.0f, 1000.0f, SEL_NEW);
    out("Auswahl Ellipse", now_us() - t, 1);
    t = now_us();
    view_ants_rebuild();
    out("Ameisen neu aufbauen", now_us() - t, 1);

    t = now_us();
    undo_step();
    doc_process_dirty();
    out("Undo + Komposit", now_us() - t, 1);

    if (pf)
        Close(pf);
    pf = 0;
}

/* "AmiPixelShop FILTERTEST ein.png ausdir": jede Korrektur und jeder Filter mit
 * Standardwerten, einmal aufs ganze Bild, einmal auf eine Auswahl an der linken
 * oberen Ecke (Rand + Kachelgrenzen). tools/filtertest.py prueft, dass ausserhalb
 * der Auswahl nichts veraendert wurde. Kein Bildschirm noetig. */
void filter_test(const char *in, const char *outdir)
{
    static const LONG cmds[] = {
        CMD_ADJ_BRICON, CMD_ADJ_LEVELS, CMD_ADJ_HUESAT, CMD_ADJ_DESAT, CMD_ADJ_INVERT,
        CMD_ADJ_THRESH, CMD_ADJ_POSTER, CMD_ADJ_CURVES,
        CMD_FLT_GAUSS, CMD_FLT_UNSHARP, CMD_FLT_NOISE, CMD_FLT_EMBOSS, CMD_FLT_MOSAIC,
        CMD_FLT_MOTION, CMD_FLT_BOX, CMD_FLT_MEDIAN, CMD_FLT_SHARPEN, CMD_FLT_SHARPEN_MORE,
        CMD_FLT_HIGHPASS, CMD_FLT_EDGES,
        CMD_ADJ_EXPOSURE, CMD_ADJ_VIBRANCE, CMD_ADJ_COLORBAL, CMD_ADJ_BW, CMD_ADJ_PHOTOFLT,
        CMD_ADJ_CHMIX, CMD_ADJ_GRADMAP, CMD_ADJ_SHADOWHI, CMD_ADJ_EQUALIZE, CMD_ADJ_SELCOLOR,
        CMD_AUTO_TONE, CMD_AUTO_CONTRAST, CMD_AUTO_COLOR,
        CMD_FLT_TWIRL, CMD_FLT_PINCH, CMD_FLT_SPHERIZE, CMD_FLT_RIPPLE, CMD_FLT_WAVE, CMD_FLT_POLAR,
        CMD_FLT_CLOUDS, CMD_FLT_DIFFCLOUDS, CMD_FLT_OILPAINT, CMD_FLT_WIND, CMD_FLT_SOLARIZE, CMD_FLT_DIFFUSE,
        CMD_FLT_MINIMUM, CMD_FLT_MAXIMUM, CMD_FLT_OFFSET, CMD_FLT_DESPECKLE, CMD_FLT_DUST, CMD_FLT_AVERAGE,
        CMD_FLT_BLUR, CMD_FLT_BLURMORE, CMD_FLT_RADIAL, CMD_FLT_CRYSTAL };
    LONG i, s;
    char path[256], err[80], line[120];
    for (i = 0; i < (LONG)(sizeof(cmds) / sizeof(cmds[0])); i++)
        for (s = 0; s < 2; s++) {
            ULONG t;
            if (!(doc = file_load(in, err))) {
                Printf("Load failed: %s\n", (ULONG)err);
                return;
            }
            curves_reset();
            if (s)          /* Auswahl ueber Kachelgrenzen, an der Ecke anliegend */
                sel_rect(0, 0, doc->w * 2 / 5 + 3, doc->h / 2 + 5, SEL_NEW);
            t = filter_perf(cmds[i]);
            sprintf(path, "%s/f%02ld_%s.png", outdir, (long)i, s ? "sel" : "all");
            if (!file_save(doc, path, err))
                Printf("Save failed: %s\n", (ULONG)err);
            sprintf(line, "%-24s %s %6ld ms\n", adjust_name(cmds[i]), s ? "sel" : "all", (long)(t / 1000));
            PutStr(line);
            undo_clear();
            doc_free(doc);
            doc = NULL;
        }
}

/* "AmiPixelShop LAYERTEST ausdir": Dokument mit Masken, Gruppe, Schnittmaske,
 * Mischmodi, Stil und Korrekturebene bauen; zusammengesetzt speichern, als .aps
 * speichern, neu laden und wieder zusammengesetzt speichern, dazu nach
 * Flatten. tools/layertest.py vergleicht: alle drei muessen gleich sein. */
static ULONG disc(LONG x, LONG y)
{
    LONG dx = x - 120, dy = y - 90, d = dx * dx + dy * dy;
    return d < 70 * 70 ? 0xFF000000 | ((ULONG)(x * 3 & 0xFF) << 16) | 0x40 << 8 | (ULONG)(y & 0xFF) :
           d < 80 * 80 ? (ULONG)((80 * 80 - d) * 255 / (80 * 80 - 70 * 70)) << 24 | 0x2050E0 : 0;
}

static ULONG lt_band(LONG x, LONG y)
{
    return (y > 40 && y < 150) ? 0xC0000000 | ((ULONG)(x & 0xFF) << 8) | 0xE04000 : 0;
}

static ULONG stripes(LONG x, LONG y)
{
    return ((x / 9) & 1) ? 0xFFF0F030 : 0x8000A0FF;
}

static char lt_prompt[200];

/* Maske im Rechteck aufdecken (Verlauf), Rest bleibt, wie er ist */
static void lt_reveal(Layer *l, LONG x0, LONG y0, LONG x1, LONG y1)
{
    LONG x, y;
    if (!mask_dense(l))
        return;
    for (y = y0; y < y1 && y < doc->h; y++)
        for (x = x0; x < x1 && x < doc->w; x++)
            l->mask[(y >> TILE_SHIFT) * doc->tw + (x >> TILE_SHIFT)]->px[((y & TILE_MASK) << TILE_SHIFT) |
                (x & TILE_MASK)] = 0xFF000000 | ((ULONG)((x - x0) * 255 / (x1 - x0)) * 0x010101);
    mask_compact(doc, l);
}

static LONG lt_mask_at(Layer *l, LONG x, LONG y)
{
    const Tile *t = mask_tile(l, (y >> TILE_SHIFT) * doc->tw + (x >> TILE_SHIFT));
    if (!t)
        return l->mask_black ? 0 : 255;
    return t->px[((y & (TILE_SIZE - 1)) << TILE_SHIFT) + (x & (TILE_SIZE - 1))] & 0xFF;
}

void layer_test(const char *outdir)
{
    char path[256], err[80];
    Layer *l;
    LayerFx *fx;
    if (!(doc = doc_new(321, 203, DOC_WHITE)))
        return;
    fill_layer(doc->layers[0], photo);
    /* Ebene 1: Scheibe mit Maske aus Auswahl, Multiplizieren, 80 % */
    l = doc->layers[doc->active];
    fill_layer(l, disc);
    sel_rect(30, 20, 260, 180, SEL_NEW);
    doc_mask_add(MASK_REVEAL_SEL);
    l->mode = BM_MULTIPLY;
    l->opacity = 204;
    /* Schnittmaske darueber: Streifen auf die Scheibe beschnitten, Overlay */
    doc_add_layer();
    l = doc->layers[doc->active];
    fill_layer(l, stripes);
    l->mode = BM_OVERLAY;
    doc_clip_toggle();
    /* Ebene mit Stil (Schatten, Kontur) in einer Gruppe, Fuellung 60 % */
    doc_add_layer();
    l = doc->layers[doc->active];
    fill_layer(l, lt_band);
    l->fill = 153;
    if ((fx = AllocVec(sizeof(LayerFx), MEMF_ANY | MEMF_CLEAR))) {
        fx->sh_on = 1; fx->sh_opacity = 75; fx->sh_angle = 120; fx->sh_dist = 6; fx->sh_size = 4;
        fx->sh_color = 0xFF000000;
        fx->st_on = 1; fx->st_size = 2; fx->st_opacity = 100; fx->st_color = 0xFFFF0000;
        /* Effekte auf der Ebene (ab 0.8) */
        fx->is_on = 1; fx->is_opacity = 75; fx->is_angle = 120; fx->is_dist = 4; fx->is_size = 5;
        fx->bv_on = 1; fx->bv_depth = 100; fx->bv_size = 5; fx->bv_angle = 120; fx->bv_hi_op = 75; fx->bv_sh_op = 75;
        fx->go_on = 1; fx->go_opacity = 30; fx->go_angle = 90; fx->go_c0 = 0x0000FF; fx->go_c1 = 0xFFFF00;
        l->fx = fx;
        l->fx_valid = FALSE;
    }
    /* generative Ebene: laengster Prompt (199 Zeichen) mit UTF-8-Umlauten */
    {
        GenInfo *g = AllocVec(sizeof(GenInfo), MEMF_ANY | MEMF_CLEAR);
        if (g) {
            LONG k;
            strcpy(g->prompt, "Gr\xC3\xBCne Wiese mit Bl\xC3\xBCmchen, ");
            for (k = strlen(g->prompt); k < 199; k++)
                g->prompt[k] = 'a' + k % 26;
            g->prompt[199] = 0;
            g->mode = GEN_REMOVE;
            l->gen = g;
            strcpy(lt_prompt, g->prompt);
        }
    }
    doc_group_layers();
    doc->layers[doc->active]->mode = BM_SCREEN;
    doc->layers[doc->active]->pass = 0;     /* isoliert, damit der Modus der Gruppe wirkt */
    /* Korrekturebene oben: Hue/Saturation */
    if (doc_new_adjust(CMD_ADJ_HUESAT, NULL)) {
        l = doc->layers[doc->active];
        l->adj->v[0] = 40; l->adj->v[1] = 25; l->adj->v[2] = -10;
        l->mask_black = 1;      /* Korrekturebene mit schwarzer Maske (fehlende Kacheln) */
        lt_reveal(l, 20, 30, 200, 120);
    }
    /* Levels mit eigenem Rot- und Blaukanal (Chunk ALVL) */
    if (doc_new_adjust(CMD_ADJ_LEVELS, NULL)) {
        static const LONG r[5] = { 30, 140, 220, 10, 250 }, b[5] = { 0, 70, 255, 40, 255 };
        l = doc->layers[doc->active];
        memcpy(l->adj->lv[0], r, sizeof(r));
        memcpy(l->adj->lv[2], b, sizeof(b));
    }
    /* Color Balance: Werte ab Index 6 liegen in AdjInfo.x (Chunk AEXT) */
    if (doc_new_adjust(CMD_ADJ_COLORBAL, NULL)) {
        l = doc->layers[doc->active];
        l->adj->v[5] = 30;      /* Mitten Cyan-Rot */
        l->adj->x[0] = -20;     /* Mitten Magenta-Gruen */
        l->adj->x[5] = -40;     /* Lichter Gelb-Blau */
        l->adj->x[6] = 0;       /* Luminanz nicht erhalten */
    }
    /* Pixelebene mit Maske "alles ausblenden" und aufgedecktem Fenster */
    doc_add_layer();
    l = doc->layers[doc->active];
    fill_layer(l, disc);
    doc_mask_add(MASK_HIDE_ALL);
    lt_reveal(l, 150, 60, 300, 190);
    doc_mark_all_dirty();
    doc_process_dirty();
    sprintf(path, "%s/before.png", outdir);
    if (!file_save(doc, path, err)) Printf("save: %s\n", (ULONG)err);
    {   /* verkettete schwarze Maske verschieben: ausserhalb des Fensters muss sie schwarz bleiben */
        static const float A[6] = { 1, 0, 10, 0, 1, 0 };
        Layer *ml = doc->layers[doc->active];
        LONG mb = ml->mask_black, b155 = lt_mask_at(ml, 155, 70), b299 = lt_mask_at(ml, 299, 70);
        mask_transform(ml, A, TRUE, "Test");
        Printf("MTRN %s (black %ld)\n",
               (ULONG)(lt_mask_at(ml, 5, 5) == 0 && lt_mask_at(ml, 165, 70) == b155 &&
                       lt_mask_at(ml, 309, 70) == b299 && lt_mask_at(ml, 155, 70) == 0 ? "ok" : "FAIL"), mb);
        {   /* zurueckschieben (naechster Nachbar, ganzzahlig = exakt) */
            static const float B[6] = { 1, 0, -10, 0, 1, 0 };
            mask_transform(ml, B, TRUE, "Test");
            PutStr(lt_mask_at(ml, 155, 70) == b155 && lt_mask_at(ml, 299, 70) == b299 ? "MTRN back ok\n" : "MTRN back FAIL\n");
        }
        undo_clear();
    }
    {   /* Gegenprobe: alle Maskenkacheln echt angelegt (wie vor mask_black) */
        LONG k;
        for (k = 0; k < doc->nlayers; k++)
            mask_dense(doc->layers[k]);
        doc_mark_all_dirty();
        doc_process_dirty();
        sprintf(path, "%s/dense.png", outdir);
        file_save(doc, path, err);
        doc_masks_compact();
    }
    sprintf(path, "%s/t.aps", outdir);
    doc->nguides = 3;           /* Hilfslinien muessen mitkommen */
    doc->guide[0] = 10;  doc->gvert[0] = 1;
    doc->guide[1] = -5;  doc->gvert[1] = 0;
    doc->guide[2] = 999; doc->gvert[2] = 0;
    /* zwei gespeicherte Auswahlen (Chunk ASEL) */
    sel_rect(5, 7, 60, 40, SEL_NEW);
    sel_save();
    sel_ellipse(100, 20, 200, 150, SEL_NEW);
    sel_save();
    sel_none();
    if (!file_save(doc, path, err)) Printf("save aps: %s\n", (ULONG)err);
    Printf("%ld layers saved\n", doc->nlayers);
    undo_clear();
    doc_free(doc);
    if (!(doc = file_load(path, err))) {
        Printf("load: %s\n", (ULONG)err);
        return;
    }
    Printf("%ld layers loaded\n", doc->nlayers);
    {
        LONG k, found = 0;
        for (k = 0; k < doc->nlayers; k++)
            if (doc->layers[k]->gen)
                found = !strcmp(doc->layers[k]->gen->prompt, lt_prompt) &&
                        doc->layers[k]->gen->mode == GEN_REMOVE ? 1 : -1;
        PutStr(found == 1 ? "GENI ok\n" : found ? "GENI FAIL: prompt/mode differ\n" : "GENI FAIL: missing\n");
    }
    PutStr(doc->nguides == 3 && doc->guide[0] == 10 && doc->gvert[0] == 1 && doc->guide[1] == -5 &&
           doc->gvert[1] == 0 && doc->guide[2] == 999 && doc->gvert[2] == 0 ? "GUID ok\n" : "GUID FAIL\n");
    {
        BOOL ok = doc->nasel == 2 && doc->asel[0] && doc->asel[1];
        if (ok) {
            sel_load(1, SEL_NEW, FALSE);
            ok = doc->hassel && doc->selx0 == 100 && doc->sely0 == 20 && doc->selx1 == 200 && doc->sely1 == 150 &&
                 doc->asel[0][10 * doc->w + 20] == 255 && doc->asel[0][50 * doc->w + 20] == 0;
            sel_none();
        }
        PutStr(ok ? "ASEL ok\n" : "ASEL FAIL\n");
    }
    doc_mark_all_dirty();
    doc_process_dirty();
    sprintf(path, "%s/after.png", outdir);
    file_save(doc, path, err);
    doc_flatten();
    doc_process_dirty();
    sprintf(path, "%s/flat.png", outdir);
    file_save(doc, path, err);
    Printf("%ld layers after flatten\n", doc->nlayers);
    undo_clear();
    doc_free(doc);
    doc = NULL;
}

/* "AmiPixelShop MOVEPERF datei": jede Pixelebene 10 Schritte ziehen, Zeiten nach RAM:perf.txt */
LONG move_only = -1;

void move_perf(void)
{
    ULONG *pvsnap = NULL;
    LONG k, i, vis[4];
    char buf[160];
    pf = Open("RAM:perf.txt", MODE_NEWFILE);
    doc_mark_all_dirty();
    doc_process_dirty();
    view_flush();
    for (k = doc->nlayers - 1; k >= 0; k--) {
        Layer *l = doc->layers[k];
        ULONG tb, tu = 0, tc = 0, td = 0, te, t0;
        char cb[4];
        if (l->kind != LK_PIXEL || !l->visible || (move_only >= 0 && k != move_only))
            continue;
        doc->active = k;
        doc->edit_mask = FALSE;
        t0 = now_us();
        move_begin();
        tb = now_us() - t0;
        {
            extern ULONG mv_t[4];
            sprintf(buf, "   start: before %ld, below-cache %ld, mask snapshot %ld, preview %ld ms\n",
                    (long)((mv_t[0] - t0) / 1000), (long)((mv_t[1] - mv_t[0]) / 1000),
                    (long)((mv_t[2] - mv_t[1]) / 1000), (long)((mv_t[3] - mv_t[2]) / 1000));
            if (pf)
                Write(pf, buf, strlen(buf));
        }
        for (i = 1; i <= 10; i++) {
            t0 = now_us();
            move_update(i * 7, i * 4);
            tu += now_us() - t0;
            t0 = now_us();
            doc_process_dirty();
            tc += now_us() - t0;
            t0 = now_us();
            view_flush();
            td += now_us() - t0;
        }
        cb[0] = doc->bcache ? 'b' : '-';
        cb[1] = doc->acache ? 'a' : '-';
        cb[2] = 0;
        /* Vergleich nur im Fenster: ausserhalb ist die Vorschau absichtlich veraltet */
        doc_vis_tiles(vis);
        pvsnap = AllocVec(doc->w * doc->h * 4, MEMF_ANY);
        if (pvsnap)
            CopyMemQuick(doc->flat, pvsnap, doc->w * doc->h * 4);
        t0 = now_us();
        move_end();
        te = now_us() - t0;
        {
            char fn[40], err[80];
            doc_mark_all_dirty();
            doc_process_dirty();
            if (pvsnap) {
                /* Vorschau (beim Ziehen) gegen exakt: Abweichungen > 3 je Kanal, Kacheln */
                LONG n = doc->w * doc->h, j, bad = 0, bt = 0, tx, ty;
                UBYTE *tb2 = AllocVec(doc->tw * doc->th, MEMF_ANY | MEMF_CLEAR);
                for (j = 0; j < n; j++) {
                    ULONG a = pvsnap[j], b = doc->flat[j], c, m = 0;
                    LONG jx = (j % doc->w) >> TILE_SHIFT, jy = (j / doc->w) >> TILE_SHIFT;
                    if (jx < vis[0] || jx > vis[2] || jy < vis[1] || jy > vis[3])
                        continue;
                    for (c = 0; c < 32; c += 8) {
                        LONG d = (LONG)((a >> c) & 0xFF) - (LONG)((b >> c) & 0xFF);
                        if (d > 3 || d < -3) m = 1;
                    }
                    if (m) {
                        bad++;
                        if (tb2) tb2[((j / doc->w) >> TILE_SHIFT) * doc->tw + ((j % doc->w) >> TILE_SHIFT)] = 1;
                    }
                }
                sprintf(buf, "   preview vs exact: %ld px differ", (long)bad);
                if (pf) Write(pf, buf, strlen(buf));
                if (tb2) {
                    for (ty = 0; ty < doc->th; ty++)
                        for (tx = 0; tx < doc->tw; tx++)
                            if (tb2[ty * doc->tw + tx] && bt++ < 40) {
                                sprintf(buf, " %ld,%ld", (long)tx, (long)ty);
                                if (pf) Write(pf, buf, strlen(buf));
                            }
                    FreeVec(tb2);
                }
                if (pf) Write(pf, "\n", 1);
                if (bad) {
                    /* Vorschau als PNG zum Ansehen */
                    ULONG *keep = doc->flat;
                    doc->flat = pvsnap;
                    sprintf(fn, "RAM:pv%ld.png", (long)k);
                    file_save(doc, fn, err);
                    doc->flat = keep;
                }
                FreeVec(pvsnap);
                pvsnap = NULL;
            }
            {
                extern unsigned long crc32(unsigned long, const unsigned char *, unsigned int);
                sprintf(buf, "   result crc %08lx\n", crc32(0, (const unsigned char *)doc->flat, doc->w * doc->h * 4));
                if (pf) Write(pf, buf, strlen(buf));
            }
        }
        sprintf(buf, "%2ld %-24.24s %s %s start %4ld  step: shift %4ld comp %4ld view %3ld = %4ld  end %4ld ms\n",
                (long)k, l->name, l->mask ? "M" : " ", cb, (long)(tb / 1000), (long)(tu / 10000), (long)(tc / 10000),
                (long)(td / 10000), (long)((tu + tc + td) / 10000), (long)(te / 1000));
        if (pf)
            Write(pf, buf, strlen(buf));
        undo_step();
        doc_process_dirty();
    }
    if (pf)
        Close(pf);
    pf = 0;
}
