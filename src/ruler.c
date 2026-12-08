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
