/*
 * icons.c - The desktop's icons: tiles of coloured glass, a white symbol on
 * each, drawn from one line of shapes (below; an app's own: its launcher's
 * icon=), so sharp at every zoom. Each is drawn once and kept. The SIEOS
 * logo is a picture (logo.c, made from logo-glass.svg by tools/mklogo.py),
 * smoothly scaled.
 *
 * Part of SIEOS. (c) Olivier Moulin. SPDX-License-Identifier: GPL-3.0-only
 */
#include "atlas.h"

extern const uint32_t logo_pal[2][64];                  /* logo.c (tools/mklogo.py) */
extern const uint8_t logo32[32 * 32], logo64[64 * 64];
void logo(int x, int y, int scale)                       /* (16 x scale wide: the picture nearest that on the screen) */
{
    int n = 16 * scale, big = (int)(((int64_t)n * draw_zoom_get()) >> 16) > 40;
    dl_pic(x, y, x + n, y + n, big ? logo64 : logo32, logo_pal[big], big ? 64 : 32, big ? 64 : 32);
}

/* ---- Drawing an icon from its line: shapes, each over the last, in a
 * 32 x 32 square; each pixel as much of a shape's colour as the shape
 * covers of it (its distance to the edge). */
static float fmax2(float a, float b) { return a > b ? a : b; }
static float fmin2(float a, float b) { return a < b ? a : b; }
static float root(float v) { if (v <= 0) return 0; float r = v > 1 ? v : 1; for (int i = 0; i < 12; i++) r = (r + v / r) / 2; return r; }
static float near_line(float x, float y, const float *a, const float *b)
{
    float dx = b[0] - a[0], dy = b[1] - a[1], l = dx * dx + dy * dy, t = l > 0 ? ((x - a[0]) * dx + (y - a[1]) * dy) / l : 0;
    t = t < 0 ? 0 : t > 1 ? 1 : t;
    dx = x - a[0] - t * dx; dy = y - a[1] - t * dy;
    return root(dx * dx + dy * dy);
}
static float near_box(float x, float y, float x0, float y0, float x1, float y1, float r)   /* (< 0: inside) */
{
    float qx = (x < (x0 + x1) / 2 ? x0 - x : x - x1) + r, qy = (y < (y0 + y1) / 2 ? y0 - y : y - y1) + r;
    float ax = fmax2(qx, 0), ay = fmax2(qy, 0);
    return root(ax * ax + ay * ay) + fmin2(fmax2(qx, qy), 0) - r;
}
static float shape(char op, const float *v, int n, float w, float x, float y)
{
    float d = 1000;
    switch (op) {
    case 'c': case 'o': { float dx = x - v[0], dy = y - v[1]; d = root(dx * dx + dy * dy) - v[2]; break; }
    case 'b': case 'r': d = near_box(x, y, v[0], v[1], v[2], v[3], v[4]); break;
    case 'l': for (int i = 0; i + 3 < n; i += 2) d = fmin2(d, near_line(x, y, v + i, v + i + 2)); return d - w / 2;
    case 'p': {
        int in = 0;
        for (int i = 0, j = n - 2; i + 1 < n; j = i, i += 2) {
            d = fmin2(d, near_line(x, y, v + j, v + i));
            if ((v[i + 1] > y) != (v[j + 1] > y) && x < (v[j] - v[i]) * (y - v[i + 1]) / (v[j + 1] - v[i + 1]) + v[i]) in = !in;
        }
        return in ? -d : d;
    }
    }
    if (op == 'o' || op == 'b') d = (d < 0 ? -d : d) - w / 2;
    return d;
}
static uint32_t over(uint32_t d, uint32_t c, float k)    /* colour c over d, k of it (the opacity of d kept or raised) */
{
    int a = (int)(d >> 24); uint32_t o = (uint32_t)((float)a + (float)(255 - a) * k) << 24;
    for (int s = 16; s >= 0; s -= 8) { int u = d >> s & 255, v = c >> s & 255; o |= (uint32_t)((float)u + (float)(v - u) * k + .5f) << s; }
    return o;
}
static uint32_t ink_of(char c)
{
    static const char k[] = "wagrbk";
    static const uint32_t v[] = { 0xffffff, 0xffc93c, 0x5fe08d, 0xff6a5e, 0x7fb2ff, 0x1b2a5c };
    const char *p = strchr(k, c);
    return p && c ? v[p - k] : 0xffffff;
}
/* s: the tile's colour (6 hexadecimal digits), then shapes: "l x y x y..."
 * a line, "p x y..." a filled polygon, "c x y r" a disc, "o x y r" a ring,
 * "r x0 y0 x1 y1 radius" a filled box, "b ..." its outline, "w n" the width
 * of lines, "i c" the ink: w a g r b k, t (the tile's own: cuts). */
static void icon_render(const char *s, int n, uint32_t *px)
{
    uint32_t tint = 0, ink = 0xffffff;
    float w = 2.6f, u = 32.0f / n;
    for (int i = 0; i < 6 && *s; i++, s++) tint = tint << 4 | (uint32_t)(*s <= '9' ? *s - '0' : (*s | 32) - 'a' + 10);
    for (int y = 0; y < n; y++)                          /* the tile: glass of its colour */
        for (int x = 0; x < n; x++) {
            float fx = (x + .5f) * u, fy = (y + .5f) * u, d = near_box(fx, fy, 1, 1, 31, 31, 8.5f), k = .5f - d / u;
            k = k < 0 ? 0 : k > 1 ? 1 : k;
            uint32_t c = 0xc4000000 | tint;
            float t = fy / 32;
            c = over(c, 0xffffff, fmax2(.42f - t * .75f, 0));           /* light from above, */
            c = over(c, 0x0a1440, fmax2(.26f - (t > .72f ? t - .72f : .72f - t) * .8f, 0));   /* deeper below the middle, */
            c = over(c, 0xffffff, fmax2(t - .78f, 0) * .9f);            /* lit again at its foot (it bends the light) */
            float e = 1 + d / (1.1f * fmax2(u, 1));                     /* the rim: bright at the top left and, less, at the bottom right */
            if (e > 0) { float g = (fx + fy) / 64; g = g < .5f ? 1 - 1.5f * g : g - .25f; c = over(c, 0xffffff, fmin2(e, 1) * g * .95f); }
            px[y * n + x] = (c & 0xffffff) | (uint32_t)((float)(c >> 24) * k) << 24;
        }
    while (*s) {
        while (*s == ' ') s++;
        char op = *s; if (!op) break;
        s++;
        while (*s == ' ') s++;
        if (op == 'i') { ink = *s == 't' ? tint : ink_of(*s); if (*s) s++; continue; }
        float v[40]; int m = 0;
        while ((*s >= '0' && *s <= '9') || *s == '.') {
            float a = 0, q = 0;
            for (; (*s >= '0' && *s <= '9') || *s == '.'; s++) if (*s == '.') q = 1; else { a = a * 10 + (float)(*s - '0'); q *= 10; }
            if (m < 40) v[m++] = q > 1 ? a / q : a;
            while (*s == ' ') s++;
        }
        for (int k = m; k < 5; k++) v[k] = 0;
        if ((op == 'l' || op == 'p') && m < 4) continue;
        if (op == 'w') { w = v[0]; continue; }
        for (int y = 0; y < n; y++)
            for (int x = 0; x < n; x++) {
                float fx = (x + .5f) * u, fy = (y + .5f) * u;
                uint32_t *d = &px[y * n + x];
                if (!(*d >> 24)) continue;
                float h = .5f - shape(op, v, m, w, fx, fy - 1.3f) / (u + 1);
                if (h > 0 && ink != tint) *d = over(*d, 0x0a1440, fmin2(h, 1) * .22f);   /* (its soft shadow in the glass) */
            }
        for (int y = 0; y < n; y++)
            for (int x = 0; x < n; x++) {
                float fx = (x + .5f) * u, fy = (y + .5f) * u, k = .5f - shape(op, v, m, w, fx, fy) / u;
                uint32_t *d = &px[y * n + x];
                if (k > 0 && *d >> 24) *d = over(*d, ink, fmin2(k, 1) * .96f);
            }
    }
}

static const char *const lines[I_N] = {
    [I_TERM] = "2b3566 w 3.2 l 8 10 14 16 8 22 i a l 17 22 24 22",
    [I_SIA] = "f0a020 r 6 7 26 21 6 p 10 19 10 27 17 20 i t p 16 9 17.6 12.6 21 14 17.6 15.4 16 19 14.4 "
        "15.4 11 14 14.4 12.6",
    [I_FOLDER] = "2f7df6 p 6 8 13 8 16 11 26 11 26 14 6 14 r 6 12.5 26 25 2.5",
    [I_FILE] = "5b6b8c r 9 5.5 23 26.5 2.5 i t w 2 l 12 11 20 11 l 12 15.5 20 15.5 l 12 20 17 20",
    [I_SETTINGS] = "7a86a8 w 2.4 l 6 10 26 10 l 6 22 26 22 c 20 10 3.6 c 12 22 3.6 i t c 20 10 1.4 c 12 22 "
        "1.4",
    [I_APP] = "5b7ef2 p 16 5 26 10.5 16 16 6 10.5 p 6 12.5 15 17.5 15 27 6 22 p 26 12.5 17 17.5 17 27 "
        "26 22",
    [I_WINDOW] = "6f8fd8 b 6 7.5 26 24.5 3 r 6 7.5 26 13 2",
    [I_PINS] = "0f9d8a r 9 9 23 23 2 w 2 l 12 5.5 12 26.5 l 16 5.5 16 26.5 l 20 5.5 20 26.5 l 5.5 12 "
        "26.5 12 l 5.5 16 26.5 16 l 5.5 20 26.5 20 i t r 12.5 12.5 19.5 19.5 1",
    [I_GIT] = "e8552d w 2.6 l 11 9 11 23 l 22 12 22 14 18 18 11 19 c 11 8.5 3.2 c 11 24 3.2 c 22 10.5 "
        "3.2",
    [I_MAIL] = "2f9df4 r 5.5 8 26.5 24 3 i t w 2.2 l 7 10.5 16 17.5 25 10.5",
    [I_CAM] = "8a5cf0 r 5.5 10 26.5 25 3.5 p 11 11 13 7 19 7 21 11 i t c 16 17.5 5 i w c 16 17.5 2.6",
};

/* An icon in a box 24 x 24 at x, y (the tile 2 wider on each side). From I_N
 * up: an app's own (atlas.c). */
void icon(int kind, int x, int y)
{
    static struct { uint32_t sum, *px; int n; } kept[I_N + MAXAPP];
    if (kind < 0 || kind >= I_N + MAXAPP) return;
    const char *s = kind < I_N ? lines[kind] : app_icon_line(kind - I_N);
    if (!s) return;
    int n = (int)(((int64_t)28 * draw_zoom_get() + 32768) >> 16);
    if (n < 8) n = 8;
    uint32_t sum = 2166136261u;
    for (const char *p = s; *p; p++) sum = (sum ^ (uint8_t)*p) * 16777619u;
    if (!kept[kind].px || kept[kind].n != n || kept[kind].sum != sum) {
        uint32_t *px = malloc((size_t)n * n * 4);
        if (!px) return;
        icon_render(s, n, px);
        free(kept[kind].px);
        kept[kind].px = px; kept[kind].n = n; kept[kind].sum = sum;
    }
    dl_icon(x - 2, y - 2, kept[kind].px, n);
}
