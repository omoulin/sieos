/*
 * draw.h - The drawing layer of the desktop: a display list rasterized
 * straight into video memory, one region at a time.
 *
 * Part of SIEOS. (c) Olivier Moulin. SPDX-License-Identifier: GPL-3.0-only
 */
#pragma once
#include <stdint.h>

extern int PW, PH;                  /* the screen, 32 bits per pixel: 1920 x 1080, or the size the
                                       firmware's screen has (UEFI; screen.c sets them) */
extern int SW, SH;                  /* the picture atlas lays out and draws in: PW x PH / the zoom */
#define CW 6                        /* a character cell of the font, in pixels at scale 1 */
#define CH 11

/* The screen (screen.c): where the SW x SH picture goes, the pitch
 * (pixels from one row to the next) and the colour order (swap: the
 * screen wants 0x00BBGGRR, Atlas draws 0x00RRGGBB). */
typedef struct { uint32_t *fb; int pitch, swap, resizable; const char *name; } screen_t;   /* (fb 0: the 3D card, card.c) */
int  screen_init(screen_t *s);      /* 0: ready, at SW x SH if the screen can take any size
                                       (resizable: QEMU's VGA and ramfb, the Pi 4's firmware);
                                       a firmware's fixed screen sets SW x SH itself. Called
                                       again with a new SW x SH: the screen changes size.
                                       PW 0: the screen's own size. */
int  screen_native(int *w, int *h); /* a resizable screen's own size (the Intel display's
                                       panel, igfx.c): 1, or 0 if it has none */
int  screen_backlight(int pct);     /* the panel's brightness in %: set it (pct >= 0) -> now; -1: none */
int  screen_wake(void);            /* after a suspend: the Intel display set up again -> 0; -1: not it */
void screen_blank(int off);        /* the panel's backlight off (1: the lid closed) or on again */
int  screen_hpd(void);             /* the Intel display's monitor ports: their hot-plug pins; -1: not it */
void screen_plug(void);            /* each monitor lit or turned off as its pin says */
long rtc_seconds(void);            /* the time of day in seconds (UTC), or -1: no clock */

void draw_init(const screen_t *s);
void dl_reset(void);                /* start a new picture */
void dl_desk(void);                 /* the desk: its colours, the whole screen */
void dl_rect(int x0, int y0, int x1, int y1, int r, uint32_t c);           /* filled, corner radius r (c FROST | tint: glass; GLOSS: glossy) */
void dl_slab(int x0, int y0, int x1, int y1, int r, uint32_t c, int hx0, int hy0, int hx1, int hy1, int square);   /* a fill, glass not worked
                                       out in the hole (what will cover it); square: 1 top left, 2 top right, 4, 8 bottom: these corners not round */
void dl_soft(int x0, int y0, int x1, int y1, int r, int s, int k, int hx0, int hy0, int hx1, int hy1, int which);   /* a soft shadow, s wide, k/256 dark */
void dl_clip(int x0, int y0, int x1, int y1, int r, int on);           /* from on 1 to on 0: drawn inside round corners (the top left one square) */
void dl_ink(int x0, int y0, int x1, int y1, int on);                   /* from on 1 to on 0: what is drawn (white) is dark where it is light behind */
void dl_frame(int x0, int y0, int x1, int y1, int r, int t, uint32_t c);   /* outline, t pixels thick */
/* Text. Its size is a 16.16 fixed-point scale (S(2): twice the font's
 * 6 x 11 pixels), any value, so text grows smoothly with the zoom. */
#define S(n) ((n) << 16)
void dl_text(int x, int y, const char *s, int n, int scale, uint32_t c,
             int cx0, int cy0, int cx1, int cy1);                         /* clipped to the box */
#define SANS (1 << 30)              /* or-ed into the scale: the proportional font (fontsans.c), for
                                       titles, labels, buttons; without it the mono one (terminals, code) */
int  text_w(int n, int scale);      /* width in pixels of n characters (mono) */
int  text_sw(const char *s, int n, int scale);   /* width in pixels of s's n characters, either font */
int  text_fit(const char *s, int n, int scale, int w);   /* how many of s's n characters fit in w pixels */
/* A pixel image: h rows of w characters, each a colour (cols[i] for keys[i];
 * '.' and ' ' leave what is under it), in a box size pixels wide (and as
 * high): each map pixel whole screen pixels (sharp), as many as fill the
 * box best, centred in it. The rows are not copied: they must stay (static data). */
void dl_icon(int x, int y, const uint32_t *px, int n);   /* n x n screen pixels, with opacity; kept until the list is drawn */
void dl_image(int x0, int y0, int x1, int y1, const uint32_t *px, int w, int h);   /* w x h pixels (0x00RRGGBB, rows
                                       one after the other) stretched into the box; not copied: they must stay */
void dl_client(int x0, int y0, int x1, int y1, const uint32_t *px, int w, int h, int raw);   /* the same; raw: another
                                       program's pixels, shown as they are (a shadow darkens them, nothing tints them); 2: but its ATLAS_SEE ones */
void dl_card(int x0, int y0, int x1, int y1, uint32_t res, int pid, const int *in, int bw, int bh, int top, const uint32_t *small);
                                    /* a program's texture on the 3D card (card.c), shown there by the card, under what is
                                       drawn after it, where in (x, y, width, height) is of a bw x bh picture filling the box;
                                       top: its first row is the top one; small: card_small's, what glass over it shows
                                       (not copied) */
void dl_pic(int x0, int y0, int x1, int y1, const uint8_t *px, const uint32_t *pal, int w, int h);   /* w x h pixels,
                                       each an index into pal (0xAARRGGBB: A its opacity), smoothly scaled into the box */
void dl_pointer(int x, int y);      /* where the mouse pointer is drawn (on top of everything) */
void present(int x0, int y0, int x1, int y1);   /* draw this region of the picture on the screen (picture coordinates) */
void present_pointer(int ox, int oy, int x, int y);   /* the pointer moved from (ox, oy): both places */
/* The colours the desktop draws in (atlas.h's C_...), the look's: glass.
 * GLOSS with FROST: stained glass, its colour lit by what is behind it. GLOSS
 * with an ALPHA: no colour at all, only the light on its edges.
 * A colour with FROST is glass of that tint (dl_rect): what is
 * behind it shows through, blurred, the tint laid over it by its ALPHA. A
 * fill or an outline with an ALPHA (and no FROST) is laid over what is
 * there, unblurred: see-through. */
#define FROST 0x02000000u
#define GLOSS 0x04000000u           /* (a solid fill with glass's light: the accent) */
#define ALPHA(k) ((uint32_t)(k) << 27)   /* k/32 of the colour (1 to 31) */
#define ALPHA_M 0xf8000000u
#define ALPHA_OF(c) ((int)((c) >> 27))
enum { PAL_BG, PAL_GLASS, PAL_LINE, PAL_ACC, PAL_TXT, PAL_DIM, PAL_BAR, PAL_TERM, PAL_TERMFG, PAL_ERR,
       PAL_SEL, PAL_GRID, PAL_INK, PAL_PANEL, PAL_FIELD, PAL_GAP, PAL_ACCT,
       PAL_CLEAR, PAL_GTXT, PAL_GDIM, PAL_GLINE, PAL_WASH, PAL_CELL, PAL_SMOKE, PAL_SMOKEFG, PAL_TAB, NPAL };
extern uint32_t pal[NPAL];
uint32_t draw_shown(uint32_t c);    /* a colour as it shows on the screen (glass: over the desk's middle) */
void draw_night(int on);            /* the look: day's palette and desk (0), or night's (1); then redraw everything */
int  draw_night_get(void);
/* The zoom, 16.16: screen pixels per picture pixel (65536: 1:1). Then
 * redraw everything (SW and SH change). */
void draw_zoom(int z);
int  draw_zoom_get(void);
/* The 3D card has the screen (card.c, docs/gl.md): the picture goes to it, the
 * programs' textures stay on it. */
int  card_init(void);               /* it is there, with its driver, and has a screen of PW x PH -> 0 */
int  card_on(void);
int  card_lost(void);               /* it stopped answering, since the last call: another screen is needed */
uint32_t *card_px(void);            /* where the pixels of the box to show go, its rows one after the other */
#define CARD_MOST ((2u << 20) - 128)        /* (so many at most) */
void card_show(int x0, int y0, int x1, int y1, int px, int more);   /* that box (px: with its pixels); more: wait for the next */
typedef struct { uint32_t res; int32_t pid, x0, y0, x1, y1, w, h; } cardw_t;
extern cardw_t cardw[8];            /* the textures in the picture (dl_card), the lowest first */
extern int cardn;
void card_small(uint32_t res, int pid, int top, uint32_t *px);   /* it, shrunk to CARD_S x CARD_S */
#define CARD_S 32
int  dl_count(void);                /* items in the display list (for the statistics) */
