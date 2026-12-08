/*
 * ruler.c - Linealwerkzeug: Abstand und Winkel messen, Bild gerade ausrichten
 *
 * Die Messlinie gehoert zum Dokument (Endpunkte in Dokumentpixeln) und ist
 * nur sichtbar, solange das Lineal gewaehlt ist. Ziehen legt eine neue an,
 * Ziehen an einem Endpunkt verschiebt ihn, Shift rastet auf 45 Grad ein.
 */
#include <exec/types.h>
#include <stdio.h>
#include <string.h>
#include <math.h>
#include "apx.h"

#define IABS(v) ((v) < 0 ? -(v) : (v))

static LONG r_drag = -1;                /* gezogener Endpunkt: 0 Anfang, 1 Ende */

static void inval_line(void)
{
    LONG x0, y0, x1, y1, t;
    if (!doc || !doc->ruler_on)
        return;
    x0 = doc2scrx(doc->rx0 + 0.5f); y0 = doc2scry(doc->ry0 + 0.5f);
    x1 = doc2scrx(doc->rx1 + 0.5f); y1 = doc2scry(doc->ry1 + 0.5f);
    if (x1 < x0) { t = x0; x0 = x1; x1 = t; }
    if (y1 < y0) { t = y0; y0 = y1; y1 = t; }
    view_inval(x0 - 8, y0 - 8, x1 + 9, y1 + 9);
}

static void cross(LONG x, LONG y)
{
    line(x - 5, y, x + 5, y, 0xFF000000);
    line(x, y - 5, x, y + 5, 0xFF000000);
    line(x - 4, y + 1, x + 4, y + 1, 0xFFFFFFFF);
    line(x + 1, y - 4, x + 1, y + 4, 0xFFFFFFFF);
}

void ruler_overlay(void)
{
    LONG x0, y0, x1, y1;
    if (!doc || tool != T_RULER || !doc->ruler_on)
        return;
    x0 = doc2scrx(doc->rx0 + 0.5f); y0 = doc2scry(doc->ry0 + 0.5f);
    x1 = doc2scrx(doc->rx1 + 0.5f); y1 = doc2scry(doc->ry1 + 0.5f);
    /* zweifarbig, damit auf hellem und dunklem Grund sichtbar */
    if (IABS(x1 - x0) >= IABS(y1 - y0))
        line(x0, y0 + 1, x1, y1 + 1, 0xFFFFFFFF);
    else
        line(x0 + 1, y0, x1 + 1, y1, 0xFFFFFFFF);
    line(x0, y0, x1, y1, 0xFF000000);
    cross(x0, y0);
    cross(x1, y1);
}

/* Winkel gegen den Uhrzeigersinn wie in Photoshop, -180..180 */
float ruler_angle(void)
{
    LONG dx = doc->rx1 - doc->rx0, dy = doc->ry1 - doc->ry0;
    if (!dx && !dy)
        return 0.0f;
    return atan2f((float)-dy, (float)dx) * (180.0f / 3.14159265f);
}

float ruler_length(void)
{
    float dx = (float)(doc->rx1 - doc->rx0), dy = (float)(doc->ry1 - doc->ry0);
    return sqrtf(dx * dx + dy * dy);
}

static void set_point(LONG k, float fx, float fy, BOOL shift)
{
    LONG x = (LONG)floorf(fx), y = (LONG)floorf(fy);
    LONG ox = k ? doc->rx0 : doc->rx1, oy = k ? doc->ry0 : doc->ry1;
    if (shift) {
        /* auf Vielfache von 45 Grad einrasten, Laenge bleibt */
        float dx = (float)(x - ox), dy = (float)(y - oy), l = sqrtf(dx * dx + dy * dy);
        float a = atan2f(dy, dx), st = 3.14159265f / 4.0f;
        a = floorf(a / st + 0.5f) * st;
        x = ox + (LONG)floorf(cosf(a) * l + 0.5f);
        y = oy + (LONG)floorf(sinf(a) * l + 0.5f);
    }
    if (k) { doc->rx1 = x; doc->ry1 = y; }
    else { doc->rx0 = x; doc->ry0 = y; }
}

void ruler_down(float dx, float dy, LONG sx, LONG sy, BOOL shift)
{
    LONG k;
    if (doc->ruler_on)
        for (k = 0; k < 2; k++) {
            LONG ex = doc2scrx((k ? doc->rx1 : doc->rx0) + 0.5f);
            LONG ey = doc2scry((k ? doc->ry1 : doc->ry0) + 0.5f);
            if (IABS(ex - sx) <= 6 && IABS(ey - sy) <= 6) {
                r_drag = k;
                return;
            }
        }
    inval_line();
    doc->rx0 = doc->rx1 = (LONG)floorf(dx);
    doc->ry0 = doc->ry1 = (LONG)floorf(dy);
    doc->ruler_on = TRUE;
    r_drag = 1;
    inval_line();
    ui_draw_options();
}

void ruler_move(float dx, float dy, BOOL shift)
{
    if (r_drag < 0)
        return;
    inval_line();
    set_point(r_drag, dx, dy, shift);
    inval_line();
    ui_draw_options();
}

void ruler_up(void)
{
    r_drag = -1;
}

void ruler_clear(void)
{
    inval_line();
    doc->ruler_on = FALSE;
    ui_draw_options();
}

/* Gerade ausrichten: um den Winkel zur naechsten Achse drehen und auf das
 * groesste Rechteck ohne leere Ecken zuschneiden (ein Protokollschritt) */
BOOL ruler_straighten(void)
{
    float a;
    if (!doc->ruler_on || (doc->rx0 == doc->rx1 && doc->ry0 == doc->ry1)) {
        status_message("Draw a line along something that should be straight first");
        return FALSE;
    }
    a = ruler_angle();
    while (a > 45.0f) a -= 90.0f;
    while (a <= -45.0f) a += 90.0f;
    if (fabsf(a) < 0.01f) {
        status_message("The line is already straight");
        return FALSE;
    }
    if (!doc_straighten(a)) {
        status_message("Not enough memory");
        return FALSE;
    }
    return TRUE;
}

/* "12.3" mit einer Nachkommastelle, ohne Gleitkomma-printf */
static void fmt1(char *s, float v)
{
    LONG t = (LONG)floorf(fabsf(v) * 10.0f + 0.5f);
    sprintf(s, "%s%ld.%ld", v < 0 && t ? "-" : "", (long)(t / 10), (long)(t % 10));
}

void ruler_info(char *s)
{
    char a[16], l[16];
    if (!doc || !doc->ruler_on) {
        strcpy(s, "Drag to measure distance and angle   Shift: 45° steps");
        return;
    }
    fmt1(a, ruler_angle());
    fmt1(l, ruler_length());
    sprintf(s, "X: %ld   Y: %ld   W: %ld   H: %ld   A: %s°   L1: %s px",
            (long)doc->rx0, (long)doc->ry0, (long)(doc->rx1 - doc->rx0), (long)(doc->ry1 - doc->ry0), a, l);
}

/* ---- Farbaufnehmer (Color Sampler): bis zu 4 Messpunkte je Dokument ----
 * Sichtbar, solange Pipette oder Farbaufnehmer gewaehlt ist. Klick setzt
 * einen Punkt, Ziehen an einem Punkt verschiebt ihn, Alt+Klick loescht. */

static LONG s_drag = -1;

static BOOL samplers_shown(void)
{
    return doc && doc->nsamp && (tool == T_SAMPLER || tool == T_EYEDROP);
}

static void inval_sampler(LONG i)
{
    LONG x = doc2scrx(doc->smpx[i] + 0.5f), y = doc2scry(doc->smpy[i] + 0.5f);
    view_inval(x - 8, y - 8, x + 24, y + 24);
}

void sampler_overlay(void)
{
    LONG i;
    if (!samplers_shown())
        return;
    for (i = 0; i < doc->nsamp; i++) {
        LONG x = doc2scrx(doc->smpx[i] + 0.5f), y = doc2scry(doc->smpy[i] + 0.5f);
        char n[2];
        circle(x, y, 5, 0xFF000000);
        circle(x, y, 4, 0xFFFFFFFF);
        line(x - 7, y, x - 3, y, 0xFF000000);
        line(x + 3, y, x + 7, y, 0xFF000000);
        line(x, y - 7, x, y - 3, 0xFF000000);
        line(x, y + 3, x, y + 7, 0xFF000000);
        n[0] = (char)('1' + i);
        n[1] = 0;
        text(x + 7, y + 5, n, 0xFF000000);
        text(x + 6, y + 4, n, 0xFFFFFFFF);
    }
}

static LONG sampler_at(LONG sx, LONG sy)
{
    LONG i;
    for (i = doc->nsamp - 1; i >= 0; i--) {
        LONG x = doc2scrx(doc->smpx[i] + 0.5f), y = doc2scry(doc->smpy[i] + 0.5f);
        if (IABS(x - sx) <= 6 && IABS(y - sy) <= 6)
            return i;
    }
    return -1;
}

static void clamp_pt(LONG *x, LONG *y)
{
    if (*x < 0) *x = 0;
    if (*y < 0) *y = 0;
    if (*x >= doc->w) *x = doc->w - 1;
    if (*y >= doc->h) *y = doc->h - 1;
}

void sampler_down(float dx, float dy, LONG sx, LONG sy, BOOL alt)
{
    LONG i = sampler_at(sx, sy), k;
    if (alt) {
        if (i >= 0) {
            inval_sampler(i);
            for (k = i; k < doc->nsamp - 1; k++) {
                doc->smpx[k] = doc->smpx[k + 1];
                doc->smpy[k] = doc->smpy[k + 1];
            }
            doc->nsamp--;
            for (k = i; k < doc->nsamp; k++)
                inval_sampler(k);        /* Nummern verschieben sich */
            ui_draw_options();
        }
        return;
    }
    if (i >= 0) {
        s_drag = i;
        return;
    }
    if (dx < 0 || dy < 0 || dx >= doc->w || dy >= doc->h)
        return;
    if (doc->nsamp >= MAX_SAMPLERS) {
        status_message("At most 4 color samplers - Alt+click one to delete it");
        return;
    }
    i = doc->nsamp++;
    doc->smpx[i] = (LONG)floorf(dx);
    doc->smpy[i] = (LONG)floorf(dy);
    s_drag = i;
    inval_sampler(i);
    ui_draw_options();
}

void sampler_move(float dx, float dy)
{
    LONG x = (LONG)floorf(dx), y = (LONG)floorf(dy);
    if (s_drag < 0)
        return;
    clamp_pt(&x, &y);
    inval_sampler(s_drag);
    doc->smpx[s_drag] = x;
    doc->smpy[s_drag] = y;
    inval_sampler(s_drag);
    ui_draw_options();
}

void sampler_up(void)
{
    s_drag = -1;
}

void sampler_clear(void)
{
    LONG i;
    for (i = 0; i < doc->nsamp; i++)
        inval_sampler(i);
    doc->nsamp = 0;
    ui_draw_options();
}

/* nach dem Neuberechnen des Bildes: Werte in der Optionsleiste nachfuehren */
void sampler_refresh(void)
{
    static ULONG last[MAX_SAMPLERS];
    LONG i;
    BOOL ch = FALSE;
    if (!doc || tool != T_SAMPLER)
        return;
    for (i = 0; i < doc->nsamp; i++) {
        ULONG c = doc_pick(doc->smpx[i], doc->smpy[i]);
        if (c != last[i]) {
            last[i] = c;
            ch = TRUE;
        }
    }
    if (ch)
        ui_draw_options();
}

/* Text fuer Messpunkt i: "#1  R 255  G 128  B 0" (sichtbares Bild) */
void sampler_info(LONG i, char *s)
{
    ULONG c;
    LONG x = doc->smpx[i], y = doc->smpy[i];
    clamp_pt(&x, &y);
    c = doc_pick(x, y);
    sprintf(s, "#%ld  R %ld  G %ld  B %ld", (long)(i + 1), (long)((c >> 16) & 0xFF),
            (long)((c >> 8) & 0xFF), (long)(c & 0xFF));
}
