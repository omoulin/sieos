/*
 * music.h - The music player's parts (docs/music.md):
 *   engine.c  a song or a radio decoded (FFmpeg), equalized, sent to the
 *             audio server, its spectrum
 *   net.c     http:// and https:// streams (user/lib's http.c, tls.c)
 *   draw.c    shapes and text in a canvas
 *   music.c   the window, the playlist, the settings
 *
 * Part of SIEOS. (c) Olivier Moulin. SPDX-License-Identifier: GPL-3.0-only
 */
#pragma once
#include <stdint.h>
#include <stddef.h>

#define RATE  48000
#define NBAND 10                                  /* the equalizer's bands */
#define NSPEC 28                                  /* the spectrum's bars */

/* ---- engine.c. One song at a time; the calls return at once, the work is
 * done by the engine's thread. */
enum { E_STOPPED, E_OPENING, E_PLAYING, E_PAUSED };
typedef struct {
    int state;
    int ended;                                    /* counts songs that came to their end */
    int failed;                                   /* counts songs that could not be played */
    int key;                                      /* a media key (MK_STOP, MK_NEXT, MK_PREV) not yet taken, or 0 */
    int live;                                     /* a radio: no length, no place to go to */
    int buffering;                                /* a radio: waiting for the network */
    double pos, len;                              /* seconds */
    int kbps, khz10, channels;                    /* (khz10: 441 for 44.1 kHz) */
    char codec[24];
    char title[256];                              /* "artist - title", from the song or the radio's announcements */
    char station[128];
    char why[96];                                 /* why it failed */
} estate_t;
typedef struct { int on; float pre, band[NBAND]; } eq_t;   /* dB */
int  engine_start(int silent);                    /* silent: nothing sent to the server (tests) */
void engine_play(const char *what);               /* a path, http:// or https:// */
void engine_stop(void);
void engine_pause(int on);
void engine_seek(double s);
void engine_volume(int vol, int balance);         /* 0..100, -100 (left) .. 100 (right) */
void engine_eq(const eq_t *e);
void engine_state(estate_t *s);
void engine_key_taken(void);
void engine_spectrum(float *bars);                /* NSPEC, 0..1: what is heard now */
double eq_gain(const eq_t *e, double hz);         /* dB, for the curve */
extern const int eq_hz[NBAND];
/* A song's length (s) and name -> 0 if it can be played (any thread). */
int  song_probe(const char *path, double *len, char *title, size_t cap);

/* ---- net.c: a stream, read by a thread of its own into 512 KiB. */
typedef struct net net_t;
net_t *net_open(const char *url, char *why, size_t cap);   /* waits for the answer; 0: why */
int    net_read(net_t *n, void *buf, int size);   /* waits for some; 0: the end; < 0: closed or broken */
int    net_ready(net_t *n);                       /* bytes waiting */
int    net_over(net_t *n);                        /* no more will come */
int    net_title(net_t *n, char *t, size_t cap);  /* the title announced changed -> 1 */
const char *net_name(net_t *n);                   /* the station's */
const char *net_type(net_t *n);                   /* Content-Type */
void   net_cancel(net_t *n);                      /* a net_read that waits returns < 0 */
void   net_close_stream(net_t *n);

/* ---- draw.c */
typedef struct { uint32_t *px; int w, h; double k; } pic_t;   /* k: pixels for one of the desktop's */
void p_fill(pic_t *p, double x0, double y0, double x1, double y1, uint32_t c);
void p_round(pic_t *p, double x0, double y0, double x1, double y1, double r, uint32_t c, int alpha);
void p_frame(pic_t *p, double x0, double y0, double x1, double y1, double r, double t, uint32_t c, int alpha);
void p_shade(pic_t *p, double x0, double y0, double x1, double y1, double r, uint32_t top, uint32_t bottom);
void p_line(pic_t *p, double x0, double y0, double x1, double y1, double t, uint32_t c);
void p_tri(pic_t *p, const double *xy, uint32_t c);
void p_curve(pic_t *p, double x0, double x1, const double *y, int n, double t, uint32_t c);   /* through n places evenly apart */
void p_dot(pic_t *p, double x, double y, double r, uint32_t c);
double p_text(pic_t *p, double x, double y, double size, const char *s, uint32_t c, double cx0, double cx1);   /* y: its middle -> its right end */
double p_textw(pic_t *p, double size, const char *s);
void p_digits(pic_t *p, double x, double y, double h, const char *s, uint32_t c, uint32_t off);   /* seven segments */
uint32_t mixc(uint32_t a, uint32_t b, int k);     /* k/256 of b over a */
void ascii(char *d, size_t cap, const char *s);   /* UTF-8 -> the font's letters (e for e acute) */
