/*
 * card.c - The desktop on QEMU's 3D card (mk/gpu3d.h, docs/gl.md), when the
 * package "gl" is installed: the card has the screen. What atlas draws goes
 * to it box by box, as one picture; a program's window drawn with OpenGL
 * is a texture that never leaves the card: a hole in the picture, which
 * the card fills. No package, no such card, or one that stops answering:
 * the other screens (screen.c), as ever.
 *
 * Part of SIEOS. (c) Olivier Moulin. SPDX-License-Identifier: GPL-3.0-only
 */
#include "atlas.h"
#include "mk/gpu3d.h"

cardw_t cardw[8];
int cardn;
static int on, lost;
static uint8_t *msg;                             /* a g3_show_t, then the pixels */

static long ask(uint64_t op, uint64_t a, uint64_t b, uint64_t c, const void *s, size_t sn, void *r, size_t rn)
{
    static long port;
    msg_t m = { .w = { op, a, b, c }, .sbuf = s, .slen = sn, .rbuf = r, .rlen = rn };
    long e = call_named(&port, "gpu3d", &m, 1);
    return e < 0 ? e : (long)m.w[0];
}

int card_on(void) { return on; }
int card_lost(void) { int l = lost; lost = 0; return l; }
uint32_t *card_px(void) { return (uint32_t *)(msg + sizeof(g3_show_t)); }

int card_init(void)
{
    siefs_stat_t st;
    on = 0;
    if (fs_stat("/bin/vgpu", &st, 0)) return -1;
    if (!msg && !(msg = malloc(sizeof(g3_show_t) + CARD_MOST * 4))) return -1;
    if (ask(G3_SCREEN, (uint64_t)PW | (uint64_t)PH << 16, 0, 0, 0, 0, 0, 0) < 0) return -1;
    on = 1;
    return 0;
}

void card_show(int x0, int y0, int x1, int y1, int px, int more)
{
    g3_show_t *s = (g3_show_t *)msg;
    s->x0 = x0; s->y0 = y0; s->x1 = x1; s->y1 = y1;
    s->flags = (px ? G3_PIXELS : 0) | (more ? G3_MORE : 0);
    s->nwin = (uint32_t)cardn;
    memcpy(s->win, cardw, sizeof s->win);
    if (ask(G3_SHOW, 0, 0, 0, msg, sizeof *s + (px ? (size_t)(x1 - x0) * (size_t)(y1 - y0) * 4 : 0), 0, 0) < 0 && on) { on = 0; lost = 1; }
}

void card_small(uint32_t res, int pid, int top, uint32_t *px)
{
    if (ask(G3_SMALL, res, (uint64_t)pid, CARD_S | CARD_S << 16 | (uint64_t)top << 32, 0, 0, px, CARD_S * CARD_S * 4) < 0) memset(px, 0, CARD_S * CARD_S * 4);
}
