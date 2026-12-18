/*
 * draw.c - Shapes and text in the music player's canvases: smooth-edged
 * (each pixel's share by its distance to the edge), in the desktop's
 * sizes, with the toolkit's own font.
 *
 * Part of SIEOS. (c) Olivier Moulin. SPDX-License-Identifier: GPL-3.0-only
 */
#include <math.h>
#include <string.h>
#include "music.h"
#define sans_fonts ui_sans_fonts                  /* (the copy in libui-posix.a, user/lib/ui/ui.mk) */
#define sans_w     ui_sans_w
#define sans_draw  ui_sans_draw
#include "../atlas/fontsans.h"

uint32_t mixc(uint32_t a, uint32_t b, int k)
{
    uint32_t rb = ((a & 0xff00ff) * (uint32_t)(256 - k) + (b & 0xff00ff) * (uint32_t)k) >> 8 & 0xff00ff;
    uint32_t g = ((a & 0xff00) * (uint32_t)(256 - k) + (b & 0xff00) * (uint32_t)k) >> 8 & 0xff00;
    return rb | g;
}
static void put(pic_t *p, int x, int y, uint32_t c, double a)
{
    if (a <= 0) return;
    uint32_t *d = &p->px[y * p->w + x];
    *d = a >= 1 ? c : mixc(*d, c, (int)(a * 256));
}
/* The pixels from x0, y0 to x1, y1 (the desktop's units, one pixel more around). */
typedef struct { int x0, y0, x1, y1; } box_t;
static box_t box(pic_t *p, double x0, double y0, double x1, double y1)
{
    box_t b = { (int)floor(x0 * p->k) - 1, (int)floor(y0 * p->k) - 1, (int)ceil(x1 * p->k) + 1, (int)ceil(y1 * p->k) + 1 };
    if (b.x0 < 0) b.x0 = 0;
    if (b.y0 < 0) b.y0 = 0;
    if (b.x1 > p->w) b.x1 = p->w;
    if (b.y1 > p->h) b.y1 = p->h;
    return b;
}
void p_fill(pic_t *p, double x0, double y0, double x1, double y1, uint32_t c)
{
    int a = (int)lround(x0 * p->k), b = (int)lround(x1 * p->k), t = (int)lround(y0 * p->k), u = (int)lround(y1 * p->k);
    for (int y = t < 0 ? 0 : t; y < u && y < p->h; y++)
        for (int x = a < 0 ? 0 : a; x < b && x < p->w; x++) p->px[y * p->w + x] = c;
}
/* How far (pixels) a pixel's middle is outside a round rectangle. */
static double off(pic_t *p, int x, int y, double x0, double y0, double x1, double y1, double r)
{
    double k = p->k, cx = (x0 + x1) / 2 * k, cy = (y0 + y1) / 2 * k;
    double dx = fabs(x + 0.5 - cx) - ((x1 - x0) / 2 - r) * k, dy = fabs(y + 0.5 - cy) - ((y1 - y0) / 2 - r) * k;
    double ox = dx > 0 ? dx : 0, oy = dy > 0 ? dy : 0, in = dx > dy ? dx : dy;
    return (ox || oy ? sqrt(ox * ox + oy * oy) : in) - r * k;
}
static double radius(double x0, double y0, double x1, double y1, double r)
{
    double m = (x1 - x0 < y1 - y0 ? x1 - x0 : y1 - y0) / 2;
    return r > m ? m : r;
}
void p_round(pic_t *p, double x0, double y0, double x1, double y1, double r, uint32_t c, int alpha)
{
    box_t b = box(p, x0, y0, x1, y1);
    r = radius(x0, y0, x1, y1, r);
    for (int y = b.y0; y < b.y1; y++)
        for (int x = b.x0; x < b.x1; x++) { double a = 0.5 - off(p, x, y, x0, y0, x1, y1, r); put(p, x, y, c, (a > 1 ? 1 : a) * alpha / 256); }
}
void p_shade(pic_t *p, double x0, double y0, double x1, double y1, double r, uint32_t top, uint32_t bottom)
{
    box_t b = box(p, x0, y0, x1, y1);
    r = radius(x0, y0, x1, y1, r);
    for (int y = b.y0; y < b.y1; y++) {
        double f = (y / p->k - y0) / (y1 - y0);
        uint32_t c = mixc(top, bottom, (int)((f < 0 ? 0 : f > 1 ? 1 : f) * 256));
        for (int x = b.x0; x < b.x1; x++) put(p, x, y, c, 0.5 - off(p, x, y, x0, y0, x1, y1, r));
    }
}
void p_frame(pic_t *p, double x0, double y0, double x1, double y1, double r, double t, uint32_t c, int alpha)
{
    box_t b = box(p, x0, y0, x1, y1);
    r = radius(x0, y0, x1, y1, r);
    for (int y = b.y0; y < b.y1; y++)
        for (int x = b.x0; x < b.x1; x++) {
            double d = off(p, x, y, x0, y0, x1, y1, r), a = 0.5 - d, i = d + t * p->k + 0.5;
            a = a > 1 ? 1 : a; i = i > 1 ? 1 : i;
            if (a > 0 && i > 0) put(p, x, y, c, a * i * alpha / 256);
        }
}
void p_line(pic_t *p, double x0, double y0, double x1, double y1, double t, uint32_t c)
{
    box_t b = box(p, fmin(x0, x1) - t, fmin(y0, y1) - t, fmax(x0, x1) + t, fmax(y0, y1) + t);
    double k = p->k, dx = (x1 - x0) * k, dy = (y1 - y0) * k, l = dx * dx + dy * dy;
    for (int y = b.y0; y < b.y1; y++)
        for (int x = b.x0; x < b.x1; x++) {
            double px = x + 0.5 - x0 * k, py = y + 0.5 - y0 * k, u = l > 0 ? (px * dx + py * dy) / l : 0;
            u = u < 0 ? 0 : u > 1 ? 1 : u;
            put(p, x, y, c, t * k / 2 + 0.5 - hypot(px - u * dx, py - u * dy));
        }
}
void p_tri(pic_t *p, const double *v, uint32_t c)    /* three points, clockwise on the screen */
{
    box_t b = box(p, fmin(v[0], fmin(v[2], v[4])), fmin(v[1], fmin(v[3], v[5])), fmax(v[0], fmax(v[2], v[4])), fmax(v[1], fmax(v[3], v[5])));
    for (int y = b.y0; y < b.y1; y++)
        for (int x = b.x0; x < b.x1; x++) {
            double a = 1;
            for (int i = 0; i < 3; i++) {
                double ax = v[2 * i] * p->k, ay = v[2 * i + 1] * p->k, ex = v[(2 * i + 2) % 6] * p->k - ax, ey = v[(2 * i + 3) % 6] * p->k - ay;
                double d = (ex * (y + 0.5 - ay) - ey * (x + 0.5 - ax)) / hypot(ex, ey) + 0.5;
                a = fmin(a, d);
            }
            put(p, x, y, c, a);
        }
}
void p_curve(pic_t *p, double x0, double x1, const double *v, int n, double t, uint32_t c)
{
    box_t b = box(p, x0, 0, x1, 0);
    for (int x = b.x0 + 1; x < b.x1 - 1; x++) {
        double f = ((x + 0.5) / p->k - x0) / (x1 - x0) * (n - 1);
        int i = f < 0 ? 0 : f >= n - 1 ? n - 2 : (int)f;
        double d = v[i + 1] - v[i], y = (v[i] + d * (f - i)) * p->k, slope = d / ((x1 - x0) / (n - 1)), s = sqrt(1 + slope * slope);
        for (int r = (int)(y - t * p->k * s) - 1; r <= (int)(y + t * p->k * s) + 1; r++)
            if (r >= 0 && r < p->h) put(p, x, r, c, t * p->k / 2 + 0.5 - fabs(r + 0.5 - y) / s);
    }
}
void p_dot(pic_t *p, double x, double y, double r, uint32_t c) { p_round(p, x - r, y - r, x + r, y + r, r, c, 256); }

static int scale(pic_t *p, double size) { return (int)(size * p->k / 11 * 65536); }   /* (size: a letter's cell) */
double p_textw(pic_t *p, double size, const char *s) { return (double)sans_w(s, (int)strlen(s), scale(p, size)) / 65536 / p->k; }
double p_text(pic_t *p, double x, double y, double size, const char *s, uint32_t c, double cx0, double cx1)
{
    int x0 = (int)(cx0 * p->k), x1 = (int)(cx1 * p->k);
    if (x0 < 0) x0 = 0;
    if (x1 > p->w) x1 = p->w;
    if (x1 > x0)
        sans_draw(p->px, p->w, 0, (int)lround(x * p->k), (int)lround((y - size / 2) * p->k), s, (int)strlen(s), scale(p, size), c, x0, 0, x1, p->h);
    return x + p_textw(p, size, s);
}

/* Seven segments, as clocks have: a character is h / 2 wide, ':' less. */
void p_digits(pic_t *p, double x, double y, double h, const char *s, uint32_t c, uint32_t dark)
{
    static const uint8_t seg[10] = { 0x3f, 0x06, 0x5b, 0x4f, 0x66, 0x6d, 0x7d, 0x07, 0x7f, 0x6f };
    double w = h * 0.5, t = h * 0.1, g = t * 0.7;
    for (; *s; s++) {
        if (*s == ':') {
            p_dot(p, x + t * 0.6, y + h * 0.3, t * 0.62, c); p_dot(p, x + t * 0.6, y + h * 0.7, t * 0.62, c);
            x += t * 2.6;
            continue;
        }
        int m = *s >= '0' && *s <= '9' ? seg[*s - '0'] : *s == '-' ? 0x40 : 0;
        const double v[7][4] = { { g, 0, w - g, 0 }, { w, g, w, h / 2 - g }, { w, h / 2 + g, w, h - g }, { g, h, w - g, h },
                                 { 0, h / 2 + g, 0, h - g }, { 0, g, 0, h / 2 - g }, { g, h / 2, w - g, h / 2 } };
        for (int pass = 0; pass < 2; pass++)
            for (int i = 0; i < 7; i++)
                if ((m >> i & 1) == pass) p_line(p, x + v[i][0], y + v[i][1], x + v[i][2], y + v[i][3], t, pass ? c : dark);
        x += w + t * 2.2;
    }
}

/* The font has ASCII only: letters lose their accents, other scripts are '?'. */
void ascii(char *d, size_t cap, const char *s)
{
    static const char *const lat =                /* U+00C0 .. U+017F, two letters each */
        "A A A A A A AEC E E E E I I I I D N O O O O O x O U U U U Y Thss"
        "a a a a a a aec e e e e i i i i d n o o o o o / o u u u u y thy "
        "A a A a A a C c C c C c C c D d D d E e E e E e E e E e G g G g "
        "G g G g H h H h I i I i I i I i I i IJijJ j K k k L l L l L l L "
        "l L l N n N n N n n N n O o O o O o OEoeR r R r R r S s S s S s "
        "S s T t T t T t U u U u U u U u U u U u W w Y y Y Z z Z z Z z s ";
    size_t n = 0;
    const uint8_t *p = (const uint8_t *)s;
    while (*p && n + 4 < cap) {
        unsigned c = *p++;
        if (c >= 0x80) {
            int more = c >= 0xf0 ? 3 : c >= 0xe0 ? 2 : c >= 0xc0 ? 1 : 0;
            unsigned v = more ? c & (0x3fu >> more) : c;   /* (a stray byte: Latin-1, as old radios send) */
            const uint8_t *q = p;
            for (int i = 0; i < more; i++) { if ((*q & 0xc0) != 0x80) { v = c; q = p; break; } v = v << 6 | (*q++ & 0x3f); }
            p = q; c = v;
        }
        if (c >= 32 && c < 127) d[n++] = (char)c;
        else if (c >= 0xc0 && c < 0x180) { const char *l = lat + 2 * (c - 0xc0); d[n++] = l[0]; if (l[1] != ' ') d[n++] = l[1]; }
        else if (c == 0x2018 || c == 0x2019 || c == 0x2bc) d[n++] = '\'';
        else if (c == 0x201c || c == 0x201d || c == 0xab || c == 0xbb) d[n++] = '"';
        else if (c >= 0x2010 && c <= 0x2015) d[n++] = '-';
        else if (c == 0x2026) { memcpy(d + n, "...", 3); n += 3; }
        else if (c == 0xa0 || c < 32) d[n++] = ' ';
        else d[n++] = '?';
    }
    d[n] = 0;
}
