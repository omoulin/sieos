/*
 * sieos.c - Doom on the desktop (docs/doom.md): doomgeneric's platform
 * functions (DG_...) on an atlas window (mk/atlas.h), built with libposix.
 *
 * The engine draws 320 x 200; its pixels are stretched to the window as
 * the old monitors showed them (4:3). A thread waits for the window's
 * events: keys pressed and released, its size, its end.
 *
 * The game's data (an IWAD): the one -iwad names, else the first found of
 * the user's own (in ~/doom, then ~), then Freedoom's, which comes with
 * the package (/lib/doom). Settings and saved games are in ~/.doom.
 *
 * Part of SIEOS. (c) Olivier Moulin. SPDX-License-Identifier: GPL-3.0-only
 */
#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/random.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include <sieos/sieos.h>
#include <mk/atlas.h>
#include "doomkeys.h"
#include "doomgeneric.h"
#include "doomtype.h"

void I_AtExit(void (*func)(void), boolean run_on_error);
void I_Quit(void);
extern int saveStringEnter;                       /* m_menu.c: a saved game's name is being typed */

enum { X_UP = 0x80, X_EXT = 0x100 };              /* ATW_RAWKEY's code (mk/proto.h: RAW_UP, RAW_EXT) */
#define NKEY 128
static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t cv = PTHREAD_COND_INITIALIZER;
static long win = -1;
static int want_w, want_h, closed;                /* (under mu) */
static uint16_t kq[NKEY];                         /* doom key | 0x100 pressed */
static unsigned kr, kw;
static uint8_t down[256];
static uint32_t *px;
static int pw, ph;
static size_t psize;
static int *colx;                                 /* a window column -> the picture's, -1: black beside it */

static long call(uint64_t op, uint64_t a, uint64_t b, const void *s, size_t sn, void *r, size_t rn)
{
    sieos_msg_t m = { .w = { op, (uint64_t)win, a, b }, .sbuf = s, .slen = sn, .rbuf = r, .rlen = rn };
    return sieos_call("atlas", &m);
}

/* ---- keys: a set-1 scancode -> Doom's key */
static int doom_key(int sc)
{
    static const char t[] = "\0\0331234567890-=\x7f\tqwertyuiop[]\r\0asdfghjkl;'`\0\\zxcvbnm,./\0*\0 ";
    static const uint8_t pad[] = { KEY_HOME, KEY_UPARROW, KEY_PGUP, '-', KEY_LEFTARROW, 0, KEY_RIGHTARROW, '+', KEY_END, KEY_DOWNARROW, KEY_PGDN, KEY_INS, KEY_DEL };
    int k = sc & 0x7f;
    if (k == 0x1d) return KEY_FIRE;               /* Ctrl, left or right */
    if (k == 0x38) return KEY_RALT;
    if (k == 0x2a || k == 0x36) return KEY_RSHIFT;
    if (k == 0x39) return KEY_USE;
    if (k == 0x33) return KEY_STRAFE_L;           /* , and . */
    if (k == 0x34) return KEY_STRAFE_R;
    if (k == 0x1c) return KEY_ENTER;
    if (k >= 0x47 && k <= 0x53) return pad[k - 0x47];   /* (the arrows, and the keypad's) */
    if (k >= 0x3b && k <= 0x44) return 0x80 + k;  /* F1..F10 */
    if (k == 0x57 || k == 0x58) return 0x80 + k;
    return sc & X_EXT || k >= (int)sizeof t - 1 ? 0 : (uint8_t)t[k];
}
static void put_key(int key, int press)           /* (mu held) */
{
    if (!key || down[key] == press) return;
    down[key] = (uint8_t)press;
    if (kw - kr < NKEY) kq[kw++ % NKEY] = (uint16_t)(key | (press ? 0x100 : 0));
}

static void *reader(void *arg)
{
    (void)arg;
    atlas_event_t e[16];
    for (;;) {
        long n = call(ATLAS_WIN_EVENT, 0, 0, 0, 0, e, sizeof e);
        pthread_mutex_lock(&mu);
        if (n < 0 && n != -EINTR) closed = 1;
        for (long i = 0; i < n && i < 16; i++) {
            if (e[i].type == ATW_SIZE) { want_w = e[i].x; want_h = e[i].y; }
            else if (e[i].type == ATW_RAWKEY) put_key(doom_key(e[i].code), !(e[i].code & X_UP));
            else if (e[i].type == ATW_FOCUS && !e[i].code) for (int k = 0; k < 256; k++) put_key(k, 0);
            else if (e[i].type == ATW_CLOSE) closed = 1;
        }
        int end = closed;
        pthread_cond_broadcast(&cv);
        pthread_mutex_unlock(&mu);
        if (end) return 0;
    }
}

int DG_GetKey(int *pressed, unsigned char *key)
{
    pthread_mutex_lock(&mu);
    int end = closed, has = kr != kw, k = has ? kq[kr++ % NKEY] : 0;
    pthread_mutex_unlock(&mu);
    if (end) { I_Quit(); exit(0); }
    if (!has) return 0;
    *pressed = k >> 8; *key = (unsigned char)k;
    if (saveStringEnter && *key == KEY_USE) *key = ' ';   /* (typing: what the keys say) */
    if (saveStringEnter && *key == KEY_STRAFE_L) *key = ',';
    if (saveStringEnter && *key == KEY_STRAFE_R) *key = '.';
    return 1;
}

/* ---- the picture */
static void quit(void)
{
    if (win >= 0) call(ATLAS_WIN_CLOSE, 0, 0, 0, 0, 0, 0);
    exit(0);
}

static int resize(int w, int h)                   /* a buffer of the window's size -> 0 */
{
    uint64_t id;
    size_t size = ((size_t)w * h * 4 + 4095) & ~(size_t)4095;
    if (getrandom(&id, sizeof id, 0) != sizeof id) return -1;
    id &= ~(1ULL << 63);
    if (sieos_shm_create(id, size) < 0) return -1;
    uint32_t *p = sieos_shm_map(id);
    long e = p ? call(ATLAS_WIN_BUFFER, id, (uint64_t)w | (uint64_t)h << 16, 0, 0, 0, 0) : -ENOMEM;
    sieos_shm_close(id);
    if (e < 0) { if (p) munmap(p, size); return -1; }
    if (px) munmap(px, psize);
    px = p; pw = w; ph = h; psize = size;
    free(colx);
    if (!(colx = malloc((size_t)w * sizeof *colx))) return -1;
    int iw = w * 3 > h * 4 ? h * 4 / 3 : w, x0 = (w - iw) / 2;   /* 4:3, centred */
    for (int x = 0; x < w; x++) colx[x] = x < x0 || x >= x0 + iw ? -1 : (int)((long)(x - x0) * DOOMGENERIC_RESX / iw);
    return 0;
}

void DG_DrawFrame(void)
{
    pthread_mutex_lock(&mu);
    while (!want_w && !closed) pthread_cond_wait(&cv, &mu);
    int w = want_w, h = want_h, end = closed;
    pthread_mutex_unlock(&mu);
    if (end || ((w != pw || h != ph) && resize(w, h))) return;
    int ih = pw * 3 > ph * 4 ? ph : pw * 3 / 4, y0 = (ph - ih) / 2, last = -2;
    for (int y = 0; y < ph; y++) {
        int sy = y < y0 || y >= y0 + ih ? -1 : (int)((long)(y - y0) * DOOMGENERIC_RESY / ih);
        uint32_t *d = px + (size_t)y * pw;
        if (sy == last) { memcpy(d, d - pw, (size_t)pw * 4); continue; }
        last = sy;
        const uint32_t *s = DG_ScreenBuffer + (size_t)(sy < 0 ? 0 : sy) * DOOMGENERIC_RESX;
        for (int x = 0; x < pw; x++) d[x] = sy < 0 || colx[x] < 0 ? 0 : s[colx[x]] & 0xffffff;
    }
    atlas_rect_t all = { 0, 0, pw, ph };
    call(ATLAS_WIN_DAMAGE, 0, 0, &all, sizeof all, 0, 0);
}

void DG_Init(void)
{
    win = call(ATLAS_WIN_OPEN, 0, 0, "Doom", 4, 0, 0);
    if (win < 0) { fprintf(stderr, "doom: no window (%ld): start it from the desktop\n", win); exit(1); }
    call(ATLAS_WIN_RAWKEYS, 1, 0, 0, 0, 0, 0);
    pthread_t t;
    if (pthread_create(&t, 0, reader, 0)) { fprintf(stderr, "doom: no thread\n"); exit(1); }
    I_AtExit(quit, 0);                            /* (the first one registered runs last) */
}
void DG_SetWindowTitle(const char *title) { call(ATLAS_WIN_TITLE, 0, 0, title, strlen(title), 0, 0); }

uint32_t DG_GetTicksMs(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint32_t)(t.tv_sec * 1000 + t.tv_nsec / 1000000);
}
void DG_SleepMs(uint32_t ms) { usleep(ms * 1000); }

/* ---- the game's data */
static char *find_iwad(const char *home)
{
    static const char *const own[] = { "doom2.wad", "plutonia.wad", "tnt.wad", "doom.wad", "doom1.wad", "freedoom2.wad", "freedoom1.wad", 0 };
    static char p[1024];
    const char *dir[] = { "doom", ".", 0 };
    for (int d = 0; home && dir[d]; d++)
        for (int i = 0; own[i]; i++) {
            snprintf(p, sizeof p, "%s/%s/%s", home, dir[d], own[i]);
            if (!access(p, R_OK)) return p;
        }
    strcpy(p, "/lib/doom/freedoom1.wad");
    return access(p, R_OK) ? 0 : p;
}

int main(int argc, char **argv)
{
    static char *av[64];
    int n = 0, named = 0;
    for (; n < argc && n < 56; n++) {
        av[n] = argv[n];
        if (n + 1 < argc && !strcmp(argv[n], "-iwad")) named = 1;
        if (n && !strcmp(av[n - 1], "-iwad")) { char *r = realpath(argv[n], 0); if (r) av[n] = r; }   /* (before we change folder) */
    }
    const char *home = getenv("HOME");
    av[n++] = "-config"; av[n++] = "default.cfg"; av[n++] = "-extraconfig"; av[n++] = "extra.cfg";   /* (else ".default.cfg") */
    if (!named) {
        char *w = find_iwad(home);
        if (!w) { fprintf(stderr, "doom: no game data: pkg install doom brings Freedoom's, or put a doom.wad in ~/doom\n"); return 1; }
        av[n++] = "-iwad"; av[n++] = w;
        printf("doom: %s\n", w);
    }
    if (home && !chdir(home) && ((mkdir(".doom", 0700) && errno != EEXIST) || chdir(".doom"))) { perror("doom: ~/.doom"); return 1; }
    doomgeneric_Create(n, av);
    for (;;) doomgeneric_Tick();
}
