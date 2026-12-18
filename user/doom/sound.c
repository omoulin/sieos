/*
 * sound.c - Doom's sound effects on SIEOS: its 8 channels mixed by a
 * thread into the audio server's stream (port "audio": 48 kHz, 16 bits,
 * stereo). The server's ring holds 683 ms: the thread stays LEAD ahead of
 * the clock, not more, so a shot is heard when it is fired. It sleeps
 * while nothing sounds. No music (it needs a synthesizer).
 *
 * An effect is a lump "DS" + its name: a header (3, the rate, the
 * length), 16 bytes of padding, unsigned 8-bit samples, 16 of padding.
 *
 * Part of SIEOS. (c) Olivier Moulin. SPDX-License-Identifier: GPL-3.0-only
 */
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <sieos/sieos.h>
#include "doomtype.h"
#include "i_sound.h"
#include "w_wad.h"
#include "z_zone.h"

#define RATE  48000
#define LEAD  (RATE * 60 / 1000)
#define CHUNK 480                                 /* 10 ms */
#define NCH   16
#define OP_WRITE 1                                /* AUDIO_WRITE (mk/proto.h) */

typedef struct { const uint8_t *s; uint32_t n, pos, step; int l, r; } chan_t;   /* pos: the fraction of a sample, 1/65536; step: what a frame adds */
static chan_t ch[NCH];
static uint32_t at[NCH];                          /* the sample each plays now */
static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t cv = PTHREAD_COND_INITIALIZER;

static int mix(int16_t *out)                      /* (mu held) CHUNK frames -> 0 if nothing sounds */
{
    int any = 0;
    static int32_t acc[2 * CHUNK];
    memset(acc, 0, sizeof acc);
    for (int c = 0; c < NCH; c++) {
        chan_t *k = &ch[c];
        if (!k->s) continue;
        any = 1;
        for (int i = 0; i < CHUNK; i++) {
            int v = k->s[at[c]] - 128;
            acc[2 * i] += v * k->l; acc[2 * i + 1] += v * k->r;
            k->pos += k->step; at[c] += k->pos >> 16; k->pos &= 0xffff;
            if (at[c] >= k->n) { k->s = 0; break; }
        }
    }
    for (int i = 0; i < 2 * CHUNK; i++) {
        int32_t v = acc[i] * 3 / 4;               /* (128 x 127 is one channel's full scale: room for a few) */
        out[i] = (int16_t)(v > 32767 ? 32767 : v < -32768 ? -32768 : v);
    }
    return any;
}

static int64_t now_frames(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * RATE + (int64_t)t.tv_nsec * RATE / 1000000000;
}

static void *mixer(void *arg)
{
    static int16_t buf[2 * CHUNK];
    int64_t sent = 0;                             /* the clock's frame up to which the ring is filled */
    (void)arg;
    for (;;) {
        pthread_mutex_lock(&mu);
        while (!mix(buf)) pthread_cond_wait(&cv, &mu);
        pthread_mutex_unlock(&mu);
        int64_t now = now_frames();
        if (sent < now) sent = now;               /* (it was silent) */
        if (sent > now + LEAD) usleep((useconds_t)((sent - now - LEAD) * 1000000 / RATE));
        for (size_t off = 0; off < sizeof buf; ) {
            sieos_msg_t m = { .w = { OP_WRITE }, .sbuf = (char *)buf + off, .slen = sizeof buf - off };
            long r = sieos_call("audio", &m);
            if (r < 0) return 0;                  /* no sound card */
            off += (size_t)r;
        }
        sent += CHUNK;
    }
}

static int lump_of(sfxinfo_t *s)
{
    char name[16];
    if (s->link) s = s->link;
    snprintf(name, sizeof name, "ds%s", s->name);
    return W_CheckNumForName(name);
}
static boolean init(boolean prefix)
{
    pthread_t t;
    (void)prefix;
    return !pthread_create(&t, 0, mixer, 0);
}
static void done(void) { pthread_mutex_lock(&mu); memset(ch, 0, sizeof ch); pthread_mutex_unlock(&mu); }
static void update(void) { }
static void level(chan_t *k, int vol, int sep)    /* vol 0..127, sep 0 (left) .. 254 (right) */
{
    k->l = vol * (254 - sep) / 127; k->r = vol * sep / 127;
    if (k->l > 127) k->l = 127;
    if (k->r > 127) k->r = 127;
}
static void params(int c, int vol, int sep)
{
    if (c < 0 || c >= NCH) return;
    pthread_mutex_lock(&mu); level(&ch[c], vol, sep); pthread_mutex_unlock(&mu);
}
static int start(sfxinfo_t *s, int c, int vol, int sep)
{
    if (c < 0 || c >= NCH || s->lumpnum < 0) return -1;
    uint32_t len = (uint32_t)W_LumpLength(s->lumpnum);
    const uint8_t *d = W_CacheLumpNum(s->lumpnum, PU_STATIC);
    if (len < 8 || d[0] != 3 || d[1]) return -1;
    uint32_t rate = d[2] | (uint32_t)d[3] << 8, n = d[4] | (uint32_t)d[5] << 8 | (uint32_t)d[6] << 16 | (uint32_t)d[7] << 24;
    if (n > len - 8 || n <= 48 || !rate) return -1;
    pthread_mutex_lock(&mu);
    ch[c] = (chan_t){ d + 24, n - 32, 0, (uint32_t)(((uint64_t)rate << 16) / RATE), 0, 0 };
    at[c] = 0;
    level(&ch[c], vol, sep);
    pthread_cond_signal(&cv);
    pthread_mutex_unlock(&mu);
    return c;
}
static void stop(int c) { if (c >= 0 && c < NCH) { pthread_mutex_lock(&mu); ch[c].s = 0; pthread_mutex_unlock(&mu); } }
static boolean playing(int c)
{
    if (c < 0 || c >= NCH) return 0;
    pthread_mutex_lock(&mu); int p = ch[c].s != 0; pthread_mutex_unlock(&mu);
    return p;
}
static void cache(sfxinfo_t *s, int n) { (void)s; (void)n; }

static snddevice_t dev[] = { SNDDEVICE_SB, SNDDEVICE_PAS, SNDDEVICE_GUS, SNDDEVICE_WAVEBLASTER, SNDDEVICE_SOUNDCANVAS, SNDDEVICE_AWE32 };
sound_module_t DG_sound_module = { dev, 6, init, done, lump_of, update, params, start, stop, playing, cache };

static boolean no_music(void) { return 0; }
static void nop(void) { }
static void nop_vol(int v) { (void)v; }
static void *no_song(void *d, int n) { (void)d; (void)n; return 0; }
static void nop_song(void *h) { (void)h; }
static void nop_play(void *h, boolean loop) { (void)h; (void)loop; }
music_module_t DG_music_module = { dev, 6, no_music, nop, nop_vol, nop, nop, no_song, nop_song, nop_play, nop, no_music, nop };
int use_libsamplerate = 0;                        /* (settings the engine's config file names) */
float libsamplerate_scale = 0.65f;
