/*
 * music - The music player (docs/music.md), an add-on package.
 *
 *   music [FILE | FOLDER | ADDRESS | LIST.m3u ...]
 *   music -t FILE...       plays them without a window (tests; -n: silent too)
 *
 *   ┌ deck ──────────────────────────────────┐  a canvas: the time, the spectrum,
 *   │ 02:41  ▂▅▇▅▃   title        kbps  kHz   │  the song, volume and balance, its
 *   │ ───────●──────────────────────────────  │  place, the buttons
 *   ├ equalizer ──────────────────────────────┤  a canvas: ten bands, the curve
 *   ├ playlist ───────────────────────────────┤  the toolkit's list and buttons
 *   └─────────────────────────────────────────┘
 *
 * Threads: this one (the window), one that waits for the window's input,
 * the engine's, a radio's reader, and one that looks into the songs added
 * (name, length). ~/.music keeps the playlist, the settings and the radios
 * added; a second `music FILE` hands its file to the one that runs.
 *
 * Part of SIEOS. (c) Olivier Moulin. SPDX-License-Identifier: GPL-3.0-only
 */
#include <dirent.h>
#include <math.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include "sieos/ui.h"
#include "music.h"

enum { MK_STOP = 0x45, MK_NEXT = 0x4B, MK_PREV = 0x4C };   /* (mk/proto.h) */

/* ---- The playlist. Songs are added and removed by the window's thread;
 * the one that looks into them finds them again by their number. */
typedef struct { char *path, *title; double len; int id, seen, bad; } song_t;
static song_t *pl;
static int npl, cap_pl, cur = -1, next_id = 1;    /* cur: the one playing, or chosen to */
static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t look = PTHREAD_COND_INITIALIZER;
static int renamed;                               /* the list has new names */

static ui_app *app;
static ui_widget *deck, *eqw, *list, *total, *addr, *address, *menu_add, *menu_radio, *menu_pre, *menu_list;
static int vol = 80, bal, shuffle, repeat, show_eq = 1, show_pl = 1, left_time;   /* repeat: 0 no, 1 the list, 2 the song */
static eq_t eq = { .on = 1 };
static estate_t st;
static char dir_last[1024], home[512];
static int failures;                              /* songs in a row that could not be played */

static int is_url(const char *s) { return !strncmp(s, "http://", 7) || !strncmp(s, "https://", 8); }
static int ends(const char *s, const char *e) { size_t a = strlen(s), b = strlen(e); return a > b && !strcasecmp(s + a - b, e); }
static int is_song(const char *s)
{
    static const char *const x[] = { ".mp3", ".m4a", ".m4b", ".aac", ".flac", ".wav", ".ogg", ".oga", ".opus", ".aif", ".aiff", ".mp4", 0 };
    for (int i = 0; x[i]; i++) if (ends(s, x[i])) return 1;
    return 0;
}
static int is_list(const char *s) { return ends(s, ".m3u") || ends(s, ".m3u8") || ends(s, ".pls"); }

static void add(const char *path, const char *title, double len)
{
    char t[512];
    const char *b = strrchr(path, '/');
    ascii(t, sizeof t, title && title[0] ? title : is_url(path) || !b ? path : b + 1);
    if (!(title && title[0]) && !is_url(path)) { char *dot = strrchr(t, '.'); if (dot && dot > t) *dot = 0; }
    pthread_mutex_lock(&mu);
    if (npl == cap_pl) {
        song_t *q = realloc(pl, (size_t)(cap_pl ? cap_pl * 2 : 64) * sizeof *pl);
        if (!q) { pthread_mutex_unlock(&mu); return; }
        pl = q; cap_pl = cap_pl ? cap_pl * 2 : 64;
    }
    pl[npl++] = (song_t){ strdup(path), strdup(t), len, next_id++, is_url(path) || (len > 0 && title), 0 };
    pthread_cond_signal(&look);
    pthread_mutex_unlock(&mu);
}
static void drop(int i)
{
    if (i < 0 || i >= npl) return;
    pthread_mutex_lock(&mu);
    free(pl[i].path); free(pl[i].title);
    memmove(pl + i, pl + i + 1, (size_t)(npl - i - 1) * sizeof *pl);
    npl--;
    pthread_mutex_unlock(&mu);
    if (cur == i) cur = -1; else if (cur > i) cur--;
}
static void *looker(void *a)                      /* each new song's name and length */
{
    for (;;) {
        char path[1024], t[300], n[300];
        int id = 0;
        pthread_mutex_lock(&mu);
        while (!id) {
            for (int i = 0; i < npl && !id; i++) if (!pl[i].seen) { id = pl[i].id; pl[i].seen = 1; snprintf(path, sizeof path, "%s", pl[i].path); }
            if (!id) pthread_cond_wait(&look, &mu);
        }
        pthread_mutex_unlock(&mu);
        double len = 0;
        int bad = song_probe(path, &len, t, sizeof t);
        if (!bad) ascii(n, sizeof n, t);
        pthread_mutex_lock(&mu);
        for (int i = 0; i < npl; i++)
            if (pl[i].id == id) {
                pl[i].bad = bad != 0; pl[i].len = len;
                if (!bad) { free(pl[i].title); pl[i].title = strdup(n); }
                renamed = 1;
            }
        pthread_mutex_unlock(&mu);
    }
    return a;
}

/* ---- Lists in files: .m3u (#EXTINF:seconds,name) and .pls (FileN=, TitleN=). */
static void read_list(const char *from, char *text)   /* from: its path or address, for relative names */
{
    char base[1024], title[300] = "", full[2048];
    double len = 0;
    int pls = ends(from, ".pls") || !strncasecmp(text, "[playlist]", 10), at = -1;
    snprintf(base, sizeof base, "%s", from);
    char *slash = strrchr(base, '/');
    if (slash) slash[1] = 0; else base[0] = 0;
    for (char *l = strtok(text, "\r\n"); l; l = strtok(0, "\r\n")) {
        while (*l == ' ') l++;
        if (pls) {
            char *eq1 = strchr(l, '=');
            if (!eq1) continue;
            if (!strncasecmp(l, "title", 5) && at >= 0 && at < npl) {
                char t[300];
                ascii(t, sizeof t, eq1 + 1);
                pthread_mutex_lock(&mu); free(pl[at].title); pl[at].title = strdup(t); pthread_mutex_unlock(&mu);
                continue;
            }
            if (strncasecmp(l, "file", 4)) continue;
            l = eq1 + 1;
        } else if (*l == '#') {
            if (!strncmp(l, "#EXTINF:", 8)) {
                char *c = strchr(l, ',');
                len = atof(l + 8);
                if (c) snprintf(title, sizeof title, "%s", c + 1);
            }
            continue;
        }
        if (!*l) continue;
        snprintf(full, sizeof full, "%s%s", is_url(l) || l[0] == '/' ? "" : base, l);
        at = npl;
        add(full, title[0] ? title : 0, len > 0 ? len : 0);
        title[0] = 0; len = 0;
    }
}
static char *slurp(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    char *b = malloc((1 << 20) + 1);
    size_t n = b ? fread(b, 1, 1 << 20, f) : 0;
    fclose(f);
    if (b) b[n] = 0;
    return b;
}
static int by_name(const void *a, const void *b) { return strcasecmp(*(char *const *)a, *(char *const *)b); }
static void add_any(const char *what, int depth)  /* a song, a list, an address, or a folder and what it holds */
{
    struct stat s;
    if (is_url(what) && !is_list(what)) { add(what, 0, 0); return; }
    if (is_list(what)) {
        char *t = 0;
        if (is_url(what)) {                           /* (a radio's .m3u or .pls: fetched) */
            char why[96];
            net_t *n = net_open(what, why, sizeof why);
            if (n && (t = calloc(1, 65537)))
                for (int at = 0, r; at < 65536 && (r = net_read(n, t + at, 65536 - at)) > 0; at += r) ;
            if (n) net_close_stream(n);
        } else t = slurp(what);
        if (t) read_list(what, t);
        free(t);
        return;
    }
    if (stat(what, &s)) return;
    if (!S_ISDIR(s.st_mode)) { add(what, 0, 0); return; }
    DIR *d = depth < 8 ? opendir(what) : 0;
    if (!d) return;
    char **names = 0;
    int n = 0;
    for (struct dirent *e; (e = readdir(d)); ) {
        if (e->d_name[0] == '.') continue;
        char p[1024];
        snprintf(p, sizeof p, "%s/%s", what, e->d_name);
        if (!is_song(p) && (stat(p, &s) || !S_ISDIR(s.st_mode))) continue;
        char **q = realloc(names, (size_t)(n + 1) * sizeof *names);
        if (!q) break;
        names = q; names[n++] = strdup(p);
    }
    closedir(d);
    if (n) qsort(names, (size_t)n, sizeof *names, by_name);
    for (int i = 0; i < n; i++) { add_any(names[i], depth + 1); free(names[i]); }
    free(names);
}
static const char *kept(const char *name)         /* ~/.music/name */
{
    static char p[2][600];
    static int k;
    k ^= 1;
    snprintf(p[k], sizeof p[k], "%s/.music/%s", home, name);
    return p[k];
}
static int write_list(const char *path)
{
    FILE *f = fopen(path, "w");
    if (!f) return -1;
    fputs("#EXTM3U\n", f);
    for (int i = 0; i < npl; i++) fprintf(f, "#EXTINF:%d,%s\n%s\n", (int)(pl[i].len + 0.5), pl[i].title, pl[i].path);
    return fclose(f);
}

/* ---- Settings: ~/.music/settings, "name value" lines. */
static void save_settings(void)
{
    FILE *f = fopen(kept("settings"), "w");
    if (!f) return;
    fprintf(f, "volume %d\nbalance %d\nshuffle %d\nrepeat %d\nshoweq %d\nshowlist %d\neq %d\npreamp %.1f\n", vol, bal, shuffle, repeat, show_eq, show_pl, eq.on, (double)eq.pre);
    for (int i = 0; i < NBAND; i++) fprintf(f, "band%d %.1f\n", i, (double)eq.band[i]);
    fprintf(f, "song %d\n", cur);
    fclose(f);
}
static int within(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }
static float db(double v) { return (float)(v < -20 ? -20 : v > 20 ? 20 : v); }
static void load_settings(void)
{
    FILE *f = fopen(kept("settings"), "r");
    char k[32];
    double v;
    while (f && fscanf(f, "%31s %lf", k, &v) == 2) {
        int n = (int)v;
        if (!strcmp(k, "volume")) vol = within(n, 0, 100);
        else if (!strcmp(k, "balance")) bal = within(n, -100, 100);
        else if (!strcmp(k, "shuffle")) shuffle = n != 0;
        else if (!strcmp(k, "repeat")) repeat = within(n, 0, 2);
        else if (!strcmp(k, "showeq")) show_eq = n != 0;
        else if (!strcmp(k, "showlist")) show_pl = n != 0;
        else if (!strcmp(k, "eq")) eq.on = n != 0;
        else if (!strcmp(k, "preamp")) eq.pre = db(v);
        else if (!strncmp(k, "band", 4) && k[4] >= '0' && k[4] <= '9') eq.band[k[4] - '0'] = db(v);
        else if (!strcmp(k, "song")) cur = n;
    }
    if (f) fclose(f);
}

/* ---- Playing: which song. */
static void refresh(void);
static void go(int i)
{
    if (i < 0 || i >= npl) return;
    cur = i;
    engine_play(pl[i].path);
    engine_state(&st);
    if (list) { ui_set_value(list, i); refresh(); }
}
static int after(int step)                        /* the song after (or before) this one, or -1 */
{
    if (!npl) return -1;
    if (shuffle && npl > 1) { int i; do i = rand() % npl; while (i == cur); return i; }
    int i = cur + step;
    if (i < 0) return repeat ? npl - 1 : 0;
    return i < npl ? i : repeat ? 0 : -1;
}
static void press_play(void)
{
    if (st.state == E_PAUSED) engine_pause(0);
    else if (st.state == E_STOPPED) go(list && ui_value(list) >= 0 ? ui_value(list) : cur >= 0 ? cur : 0);
    else engine_seek(0);
}
static void press_pause(void) { if (st.state == E_PLAYING) engine_pause(1); else if (st.state == E_PAUSED) engine_pause(0); else press_play(); }
static void step(int d)
{
    if (d < 0 && st.state == E_PLAYING && st.pos > 4) { engine_seek(0); return; }
    int i = after(d);
    if (i >= 0) go(i); else engine_stop();
}
static void follow(void)                          /* what the engine did since the last look */
{
    static int ended, failed;
    engine_state(&st);
    if (st.key) {
        engine_key_taken();
        if (st.key == MK_NEXT) step(1); else if (st.key == MK_PREV) step(-1);
        return;
    }
    if (st.state == E_PLAYING && st.pos > 1) failures = 0;
    if (st.ended != ended) {
        ended = st.ended;
        int i = repeat == 2 ? cur : after(1);
        if (i >= 0) go(i);
    } else if (st.failed != failed) {
        failed = st.failed;
        if (cur >= 0 && cur < npl) pl[cur].bad = 1;
        renamed = 1;
        int i = after(1);
        if (++failures < npl && failures < 20 && i >= 0 && repeat != 2) go(i);   /* (not for ever) */
    }
}

/* ---- The look: the desktop's colours; the displays are dark glass by day too. */
static const ui_theme *T;
static uint32_t glass0, glass1, lit, unlit, faint;
static void colours(void)
{
    T = ui_theme_of(app);
    int night = T->look == UI_LOOK_NIGHT;
    glass0 = night ? 0x0a0d15 : 0x0e1a44; glass1 = night ? 0x141a2a : 0x1d3372;
    lit = T->accent; unlit = mixc(glass0, lit, 26); faint = mixc(glass1, 0xffffff, 150);
}
static pic_t pic_of(ui_widget *w)
{
    pic_t p;
    p.px = ui_canvas_pixels(w, &p.w, &p.h);
    p.k = ui_scale(app, 1000) / 1000.0;
    return p;
}
enum { B_NONE, B_PREV, B_PLAY, B_PAUSE, B_STOP, B_NEXT, B_OPEN, B_SHUF, B_REP, B_EQ, B_PL, B_TIME, B_VOL, B_BAL, B_SEEK, B_ON, B_PRESET, B_PRE, B_BAND };
typedef struct { int id; double x0, y0, x1, y1; } spot_t;
static spot_t dspot[24], espot[24];
static int nd, ne, hot, held;                     /* hot: the one under the pointer; held: the one pressed */
static void spot(spot_t *s, int *n, int id, double x0, double y0, double x1, double y1) { s[(*n)++] = (spot_t){ id, x0, y0, x1, y1 }; }
static const spot_t *spot_of(const spot_t *s, int n, int id) { for (int i = 0; i < n; i++) if (s[i].id == id) return &s[i]; return 0; }
static int spot_at(const spot_t *s, int n, double x, double y)
{
    for (int i = 0; i < n; i++) if (x >= s[i].x0 && x < s[i].x1 && y >= s[i].y0 && y < s[i].y1) return s[i].id;
    return B_NONE;
}
static void glass(pic_t *p, double x0, double y0, double x1, double y1)
{
    p_shade(p, x0, y0, x1, y1, 9, glass1, glass0);
    p_frame(p, x0, y0, x1, y1, 9, 1, 0xffffff, 60);
}
static void pill(pic_t *p, int id, double x0, double y0, double x1, double y1, const char *t, int on)
{
    uint32_t g = on ? T->accent : T->face, c = on ? T->ink : T->text;
    if (hot == id) g = mixc(g, on ? 0xffffff : T->accent, 60);
    p_round(p, x0, y0, x1, y1, 99, g, 256);
    p_frame(p, x0, y0, x1, y1, 99, 1, on ? T->accent : T->line, 256);
    p_text(p, (x0 + x1 - p_textw(p, 17, t)) / 2, (y0 + y1) / 2, 17, t, c, x0, x1);
}
static void slider(pic_t *p, int id, double x0, double x1, double y, double at, double from)   /* at, from: 0..1 */
{
    double x = x0 + (x1 - x0) * at, f = x0 + (x1 - x0) * from;
    p_round(p, x0, y - 2.5, x1, y + 2.5, 3, mixc(T->bg, T->text, 60), 256);
    p_round(p, fmin(x, f), y - 2.5, fmax(x, f), y + 2.5, 3, T->accent, 256);
    p_dot(p, x, y, hot == id || held == id ? 9 : 8, T->accent);
    p_dot(p, x, y, 4.5, T->bg);
}
static void clock_text(char *t, size_t n, double s)
{
    int v = s > 0 ? (int)s : 0;
    if (v >= 3600) snprintf(t, n, "%d:%02d:%02d", v / 3600, v / 60 % 60, v % 60);
    else snprintf(t, n, "%d:%02d", v / 60, v % 60);
}

/* ---- The deck, in three parts drawn apart: the display (30 times a second), the seek bar, the rest. */
#define DECK_H 240
static double DW(pic_t *p) { return p->w / p->k; }
static void damage(ui_widget *w, pic_t *p, double x0, double y0, double x1, double y1)
{
    ui_canvas_damage(w, (int)(x0 * p->k), (int)(y0 * p->k), (int)ceil((x1 - x0) * p->k) + 1, (int)ceil((y1 - y0) * p->k) + 1);
}
static float bars[NSPEC], caps[NSPEC];
static double scroll;                             /* the title, moving when it is too long */
static void draw_display(int moving)
{
    pic_t p = pic_of(deck);
    if (!p.px) return;
    double w = DW(&p), x1 = w * 0.42, bw = (x1 - 12 - 24) / NSPEC;
    char t[32], title[300];
    glass(&p, 12, 12, x1, 136);
    clock_text(t, sizeof t, left_time && st.len > 0 ? st.len - st.pos : st.pos);
    if (strlen(t) == 4) { memmove(t + 1, t, 5); t[0] = '0'; }
    int on = st.state != E_STOPPED;
    double h = 40, dw = 0;
    for (const char *c = t; *c; c++) dw += *c == ':' ? h * 0.26 : h * 0.72;
    if (st.state != E_PAUSED || time(0) % 2) p_digits(&p, x1 - dw - 10, 26, h, t, on ? lit : unlit, unlit);
    if (left_time && st.len > 0) p_line(&p, x1 - dw - 26, 46, x1 - dw - 18, 46, 3, lit);
    double ix = 28, iy = 46;                      /* what it does: a small sign */
    if (st.state == E_PLAYING && !st.buffering) { double v[6] = { ix, iy - 8, ix + 14, iy, ix, iy + 8 }; p_tri(&p, v, lit); }
    else if (st.state == E_PAUSED) { p_round(&p, ix, iy - 8, ix + 5, iy + 8, 1, lit, 256); p_round(&p, ix + 9, iy - 8, ix + 14, iy + 8, 1, lit, 256); }
    else if (st.state == E_STOPPED) p_round(&p, ix, iy - 7, ix + 14, iy + 7, 2, unlit, 256);
    else for (int i = 0; i < 3; i++) p_dot(&p, ix + 2 + i * 7, iy, 2.4, time(0) % 3 >= i ? lit : unlit);
    for (int i = 0; i < NSPEC; i++) {             /* the spectrum: bars fall slower than they rise, their tops slower still */
        double x = 24 + i * bw, y = 126, top = 48 * bars[i];
        for (double s = 0; s < 48; s += 4) {
            uint32_t c = s < top ? mixc(lit, 0xff5a3c, (int)(s * s / 48 / 48 * 230)) : mixc(glass0, 0xffffff, 14);
            p_fill(&p, x, y - s - 3, x + bw - 2, y - s, c);
        }
        if (caps[i] > 0.02f) p_fill(&p, x, y - 49 * caps[i] - 2, x + bw - 2, y - 49 * caps[i], faint);
    }
    damage(deck, &p, 12, 12, x1 + 1, 137);

    double a = x1 + 12, b = w - 12;               /* the song */
    glass(&p, a, 12, b, 46);
    if (st.state == E_STOPPED && cur >= 0 && cur < npl) snprintf(title, sizeof title, "%d. %s%s%s", cur + 1, pl[cur].title, st.why[0] && pl[cur].bad ? ": " : "", pl[cur].bad ? st.why : "");
    else if (st.state == E_STOPPED) snprintf(title, sizeof title, "SIEOS Music");
    else if (st.state == E_OPENING) snprintf(title, sizeof title, "%s", cur >= 0 && cur < npl && is_url(pl[cur].path) ? "connecting..." : "");
    else {
        char n[280];
        ascii(n, sizeof n, cur >= 0 && cur < npl && !is_url(pl[cur].path) ? pl[cur].title : st.title);   /* (a list's name for it) */
        snprintf(title, sizeof title, "%d. %s", cur + 1, n);
    }
    double tw = p_textw(&p, 20, title), room = b - a - 24;
    if (tw > room) {
        strncat(title, "   ***   ", sizeof title - strlen(title) - 1);
        tw = p_textw(&p, 20, title);
        if (moving) scroll += 1.0;
        if (scroll >= tw) scroll -= tw;
        p_text(&p, a + 12 - scroll, 29, 20, title, lit, a + 10, b - 10);
        p_text(&p, a + 12 - scroll + tw, 29, 20, title, lit, a + 10, b - 10);
    } else { scroll = 0; p_text(&p, a + 12, 29, 20, title, on ? lit : faint, a + 10, b - 10); }
    damage(deck, &p, a, 12, b + 1, 47);
}
static void draw_info(void)                       /* kbps, kHz, the codec, mono or stereo */
{
    pic_t p = pic_of(deck);
    if (!p.px) return;
    double w = DW(&p), a = w * 0.42 + 12, b = w - 12, x = a;
    char t[64];
    p_fill(&p, a, 50, b, 78, T->bg);
    if (st.state == E_PLAYING || st.state == E_PAUSED) {
        if (st.kbps) { snprintf(t, sizeof t, "%d", st.kbps); x = p_text(&p, x, 64, 19, t, T->acctext, a, b) + 4; x = p_text(&p, x, 64, 16, "kbps", T->dim, a, b) + 14; }
        snprintf(t, sizeof t, st.khz10 % 10 ? "%d.%d" : "%d", st.khz10 / 10, st.khz10 % 10);
        x = p_text(&p, x, 64, 19, t, T->acctext, a, b) + 4; x = p_text(&p, x, 64, 16, "kHz", T->dim, a, b) + 14;
        for (char *c = strcpy(t, st.codec); *c; c++) if (*c >= 'a' && *c <= 'z') *c -= 32;
        x = p_text(&p, x, 64, 16, t, T->text, a, b) + 14;
        if (st.live) x = p_text(&p, x, 64, 16, st.buffering ? "BUFFERING" : "LIVE", T->acctext, a, b) + 14;
    }
    int on = st.state == E_PLAYING || st.state == E_PAUSED;
    double sw = p_textw(&p, 16, "stereo"), mw = p_textw(&p, 16, "mono");
    if (b - sw - mw - 12 > x) {
        p_text(&p, b - sw, 64, 16, "stereo", on && st.channels >= 2 ? T->acctext : T->dim, a, b);
        p_text(&p, b - sw - mw - 12, 64, 16, "mono", on && st.channels == 1 ? T->acctext : T->dim, a, b);
    }
    damage(deck, &p, a, 50, b, 78);
}
static void draw_levels(void)                     /* volume and balance */
{
    pic_t p = pic_of(deck);
    if (!p.px) return;
    double w = DW(&p), a = w * 0.42 + 12, b = w - 12, m = a + (b - a) * 0.62, y = 106;
    char t[16];
    p_fill(&p, a - 2, 82, b + 2, 138, T->bg);
    double v[6] = { a + 8, y - 7, a + 8, y + 7, a + 1, y };   /* a loudspeaker */
    p_fill(&p, a, y - 3, a + 4, y + 3, T->text); p_tri(&p, v, T->text);
    if (vol > 0) p_line(&p, a + 12, y - 4, a + 12, y + 4, 2, T->text);
    if (vol > 50) p_line(&p, a + 16, y - 7, a + 16, y + 7, 2, T->text);
    slider(&p, B_VOL, a + 32, m - 18, y, vol / 100.0, 0);
    p_text(&p, m + 4, y, 16, "L", T->dim, a, b); p_text(&p, b - 8, y, 16, "R", T->dim, a, b);
    slider(&p, B_BAL, m + 24, b - 20, y, (bal + 100) / 200.0, 0.5);
    snprintf(t, sizeof t, "%d%%", vol);
    p_text(&p, a + 32, y + 20, 15, t, T->dim, a, b);
    if (bal) snprintf(t, sizeof t, "%d%% %s", abs(bal), bal < 0 ? "left" : "right"); else snprintf(t, sizeof t, "centre");
    p_text(&p, m + 24, y + 20, 15, t, T->dim, a, b);
    damage(deck, &p, a - 2, 82, b + 2, 138);
}
static double seeking = -1;                       /* 0..1: the place under the pointer while it is held */
static void draw_seek(void)
{
    pic_t p = pic_of(deck);
    if (!p.px) return;
    double w = DW(&p), y = 160, f = seeking >= 0 ? seeking : st.len > 0 ? st.pos / st.len : 0;
    char t[32];
    p_fill(&p, 0, 144, w, 176, T->bg);
    clock_text(t, sizeof t, seeking >= 0 ? seeking * st.len : st.pos);
    p_text(&p, 14, y, 16, t, T->dim, 0, 66);
    if (st.len > 0) { clock_text(t, sizeof t, st.len); p_text(&p, w - 14 - p_textw(&p, 16, t), y, 16, t, T->dim, 0, w); }
    if (st.len > 0) slider(&p, B_SEEK, 72, w - 72, y, f > 1 ? 1 : f, 0);
    else p_round(&p, 72, y - 2.5, w - 72, y + 2.5, 3, mixc(T->bg, T->text, 40), 256);
    damage(deck, &p, 0, 144, w, 176);
}
static void draw_buttons(void)
{
    pic_t p = pic_of(deck);
    if (!p.px) return;
    double w = DW(&p), y = 205, x = 14, r = 19;
    p_fill(&p, 0, 178, w, DECK_H, T->bg);
    for (int id = B_PREV; id <= B_OPEN; id++, x += 2 * r + 7) {
        double cx = x + r, big = id == B_PLAY ? 22 : r;
        int on = id == B_PLAY && st.state == E_PLAYING;
        if (id == B_OPEN) { x += 8; cx += 8; }
        uint32_t g = id == B_PLAY ? T->accent : T->face, c = id == B_PLAY ? T->ink : T->text;
        if (id == B_PAUSE && st.state == E_PAUSED) { g = T->accent; c = T->ink; }
        if (hot == id) g = mixc(g, g == T->accent ? 0xffffff : T->accent, 60);
        p_round(&p, cx - big, y - big, cx + big, y + big, big, g, 256);
        p_frame(&p, cx - big, y - big, cx + big, y + big, big, 1, on ? T->text : T->line, 256);
        if (id == B_PLAY) { double v[6] = { cx - 6, y - 9, cx + 10, y, cx - 6, y + 9 }; p_tri(&p, v, c); }
        if (id == B_PAUSE) { p_round(&p, cx - 6, y - 7, cx - 2, y + 7, 1, c, 256); p_round(&p, cx + 2, y - 7, cx + 6, y + 7, 1, c, 256); }
        if (id == B_STOP) p_round(&p, cx - 6, y - 6, cx + 6, y + 6, 1.5, c, 256);
        if (id == B_NEXT) { double v[6] = { cx - 7, y - 7, cx + 4, y, cx - 7, y + 7 }; p_tri(&p, v, c); p_round(&p, cx + 4, y - 7, cx + 7, y + 7, 1, c, 256); }
        if (id == B_PREV) { double v[6] = { cx + 7, y - 7, cx + 7, y + 7, cx - 4, y }; p_tri(&p, v, c); p_round(&p, cx - 7, y - 7, cx - 4, y + 7, 1, c, 256); }
        if (id == B_OPEN) { double v[6] = { cx, y - 8, cx + 8, y + 1, cx - 8, y + 1 }; p_tri(&p, v, c); p_round(&p, cx - 8, y + 4, cx + 8, y + 7, 1, c, 256); }
    }
    static const char *const rep[] = { "Repeat", "Repeat all", "Repeat one" };
    double e = w - 12;
    pill(&p, B_PL, e - 60, y - 15, e, y + 15, "List", show_pl); e -= 68;
    pill(&p, B_EQ, e - 54, y - 15, e, y + 15, "EQ", show_eq); e -= 62;
    if (e - 112 > x + 8) { pill(&p, B_REP, e - 112, y - 15, e, y + 15, rep[repeat], repeat); e -= 120; }
    if (e - 88 > x + 8) pill(&p, B_SHUF, e - 88, y - 15, e, y + 15, "Shuffle", shuffle);
    damage(deck, &p, 0, 178, w, DECK_H);
}
static void deck_spots(void)                      /* where each thing is (as drawn above) */
{
    pic_t p = pic_of(deck);
    double w = DW(&p), a = w * 0.42 + 12, b = w - 12, m = a + (b - a) * 0.62, x = 14;
    nd = 0;
    for (int id = B_PREV; id <= B_OPEN; id++, x += 45) { if (id == B_OPEN) x += 8; spot(dspot, &nd, id, x - 2, 183, x + 41, 228); }
    double e = w - 12;
    spot(dspot, &nd, B_PL, e - 60, 190, e, 220); e -= 68;
    spot(dspot, &nd, B_EQ, e - 54, 190, e, 220); e -= 62;
    if (e - 112 > x + 8) { spot(dspot, &nd, B_REP, e - 112, 190, e, 220); e -= 120; }
    if (e - 88 > x + 8) spot(dspot, &nd, B_SHUF, e - 88, 190, e, 220);
    spot(dspot, &nd, B_TIME, 12, 12, a - 12, 70);
    spot(dspot, &nd, B_VOL, a + 32, 92, m - 18, 120);
    spot(dspot, &nd, B_BAL, m + 24, 92, b - 20, 120);
    if (st.len > 0) spot(dspot, &nd, B_SEEK, 72, 146, w - 72, 174);
}
static void draw_deck(void)
{
    pic_t p = pic_of(deck);
    if (!p.px) return;
    p_fill(&p, 0, 0, DW(&p), p.h / p.k, T->bg);
    damage(deck, &p, 0, 0, DW(&p), p.h / p.k);
    deck_spots();
    draw_display(0); draw_info(); draw_levels(); draw_seek(); draw_buttons();
}

/* ---- The equalizer. */
#define EQ_H 224
#define EQ_Y0 120                                 /* the sliders' top (+20 dB) and bottom (-20) */
#define EQ_Y1 194
static double band_x(double w, int i) { return i < 0 ? 46 : 118 + (w - 118 - 34) * i / (NBAND - 1); }
static const struct { const char *name; float pre, b[NBAND]; } presets[] = {
    { "Flat", 0, { 0 } },
    { "Rock", -4, { 5, 4, 2, -1, -2, 1, 3, 5, 5, 5 } },
    { "Pop", -3, { -1, 2, 4, 4, 2, 0, -1, -1, 1, 1 } },
    { "Dance", -5, { 7, 6, 2, 0, -1, -3, -2, 0, 2, 2 } },
    { "Jazz", -3, { 3, 2, 1, 2, -1, -1, 0, 2, 3, 3 } },
    { "Classical", -2, { 0, 0, 0, 0, 0, 0, -2, -3, -3, -4 } },
    { "Voice", -3, { -5, -3, 0, 2, 4, 4, 2, 0, -2, -3 } },
    { "More bass", -6, { 8, 7, 5, 2, 0, 0, 0, 0, 0, 0 } },
    { "More treble", -6, { 0, 0, 0, 0, 0, 2, 5, 7, 8, 8 } },
    { "Headphones", -4, { 4, 3, 1, -1, -1, 1, 2, 3, 4, 4 } },
};
static int preset = -1;                           /* the one chosen, until a band moves */
static void draw_eq(void)
{
    pic_t p = pic_of(eqw);
    if (!p.px || p.h < 10) return;
    double w = DW(&p), x0 = 12, x1 = w - 12;
    char t[16];
    p_fill(&p, 0, 0, w, p.h / p.k, T->bg);
    p_fill(&p, 12, 0, w - 12, 1, T->line);
    p_text(&p, 14, 22, 19, "Equalizer", T->text, 0, w);
    ne = 0;
    spot(espot, &ne, B_ON, w - 214, 8, w - 158, 36); spot(espot, &ne, B_PRESET, w - 148, 8, w - 12, 36);
    pill(&p, B_ON, w - 214, 8, w - 158, 36, eq.on ? "On" : "Off", eq.on);
    pill(&p, B_PRESET, w - 148, 8, w - 12, 36, preset >= 0 ? presets[preset].name : "Presets", 0);
    glass(&p, x0, 44, x1, 104);                   /* the curve: what each frequency gains, 20 Hz to 20 kHz */
    p_fill(&p, x0 + 8, 74, x1 - 8, 74.8, mixc(glass0, 0xffffff, 50));
    eq_t e = eq;
    if (!eq.on) memset(&e, 0, sizeof e);
    double pts[200];
    for (int i = 0; i < 200; i++) {
        double y = 74 - eq_gain(&e, 20 * pow(1000, i / 199.0)) * 26 / 24;
        pts[i] = y < 48 ? 48 : y > 100 ? 100 : y;
    }
    p_curve(&p, x0 + 10, x1 - 10, pts, 200, 2, eq.on ? lit : faint);
    p_text(&p, 66, EQ_Y0, 14, "+20", T->dim, 0, w); p_text(&p, 66, (EQ_Y0 + EQ_Y1) / 2, 14, "0 dB", T->dim, 0, w); p_text(&p, 66, EQ_Y1, 14, "-20", T->dim, 0, w);
    for (int i = -1; i < NBAND; i++) {
        double x = band_x(w, i), v = i < 0 ? eq.pre : eq.band[i], mid = (EQ_Y0 + EQ_Y1) / 2.0, y = mid - v * (EQ_Y1 - EQ_Y0) / 40;
        uint32_t c = eq.on ? T->accent : T->dim;
        p_round(&p, x - 2.5, EQ_Y0, x + 2.5, EQ_Y1, 3, mixc(T->bg, T->text, 60), 256);
        p_round(&p, x - 2.5, fmin(y, mid), x + 2.5, fmax(y, mid), 3, c, 256);
        p_dot(&p, x, y, hot == B_PRE + 1 + i || held == B_PRE + 1 + i ? 9 : 8, c);
        p_dot(&p, x, y, 4.5, T->bg);
        if (i < 0) snprintf(t, sizeof t, "preamp"); else if (eq_hz[i] < 1000) snprintf(t, sizeof t, "%d", eq_hz[i]); else snprintf(t, sizeof t, "%dK", eq_hz[i] / 1000);
        p_text(&p, x - p_textw(&p, 15, t) / 2, EQ_Y1 + 18, 15, t, T->dim, 0, w);
        spot(espot, &ne, B_PRE + 1 + i, x - 14, EQ_Y0 - 10, x + 14, EQ_Y1 + 10);
    }
    ui_canvas_damage(eqw, 0, 0, p.w, p.h);
}

/* ---- The list. */
static const char *cell(void *d, int row, int col)
{
    static char t[600];
    (void)d;
    pthread_mutex_lock(&mu);
    t[0] = 0;
    if (row < npl) {
        if (col == 0) snprintf(t, sizeof t, "%s%d", row == cur && st.state != E_STOPPED ? "> " : "", row + 1);
        else if (col == 1) snprintf(t, sizeof t, "%s%s", pl[row].title, pl[row].bad ? "  (cannot be played)" : "");
        else if (is_url(pl[row].path)) snprintf(t, sizeof t, "radio");
        else if (pl[row].len > 0) clock_text(t, sizeof t, pl[row].len);
    }
    pthread_mutex_unlock(&mu);
    return t;
}
static void refresh(void)
{
    char t[64], c[32];
    double s = 0;
    pthread_mutex_lock(&mu);
    renamed = 0;
    for (int i = 0; i < npl; i++) s += pl[i].len;
    pthread_mutex_unlock(&mu);
    ui_list_model(list, npl, cell, 0);
    clock_text(c, sizeof c, s);
    snprintf(t, sizeof t, "%d %s, %s", npl, npl == 1 ? "song" : "songs", c);
    ui_set_text(total, t);
}
static void play_row(ui_widget *w, void *d) { (void)d; failures = 0; go(ui_value(w)); }
static void added(int from, int play)
{
    refresh();
    write_list(kept("playlist.m3u"));
    if (play && from < npl) { failures = 0; go(from); }
}

/* ---- Menus and dialogs. */
static void under(ui_widget *menu, ui_widget *w) { int x, y, ww, h; ui_bounds(w, &x, &y, &ww, &h); ui_popup(menu, x, y + h); }
static void file_chosen(ui_widget *w, void *d)
{
    if (!ui_value(w)) return;
    char p[1024];
    snprintf(p, sizeof p, "%s", ui_text(w));
    snprintf(dir_last, sizeof dir_last, "%s", p);
    char *s = strrchr(dir_last, '/');
    if (s && s > dir_last) *s = 0;
    int from = npl;
    add_any(d ? dir_last : p, 0);
    added(from, st.state == E_STOPPED);
}
static void add_file(ui_widget *w, void *d) { (void)w; ui_file_dialog(app, 0, dir_last[0] ? dir_last : home, 0, file_chosen, d); }
#define SONGS "/lib/music/songs/songs.m3u"           /* the songs that came with the system (the package songs) */
static void add_songs(ui_widget *w, void *d) { int from = npl; (void)w; (void)d; add_any(SONGS, 0); if (npl > from) added(from, st.state == E_STOPPED); }
static void add_music(ui_widget *w, void *d)
{
    char p[600];
    int from = npl;
    (void)w; (void)d;
    snprintf(p, sizeof p, "%s/Music", home);
    add_any(p, 0);
    if (npl == from) ui_message(app, "No songs", "There is no song in the folder Music of your home folder.");
    else added(from, st.state == E_STOPPED);
}
static void remove_row(ui_widget *w, void *d)
{
    int i = ui_value(list);
    (void)w; (void)d;
    if (i == cur && st.state != E_STOPPED) engine_stop();
    drop(i);
    refresh();
    ui_set_value(list, i < npl ? i : npl - 1);
    write_list(kept("playlist.m3u"));
}
static void clear_all(ui_widget *w, void *d) { (void)w; (void)d; engine_stop(); while (npl) drop(npl - 1); refresh(); write_list(kept("playlist.m3u")); }
static int by_title(const void *a, const void *b) { return strcasecmp(((const song_t *)a)->title, ((const song_t *)b)->title); }
static void sort_all(ui_widget *w, void *d)
{
    int id = cur >= 0 && cur < npl ? pl[cur].id : 0;
    (void)w; (void)d;
    pthread_mutex_lock(&mu);
    qsort(pl, (size_t)npl, sizeof *pl, by_title);
    for (int i = 0; i < npl; i++) if (pl[i].id == id) cur = i;
    pthread_mutex_unlock(&mu);
    added(0, 0);
}
static void saved(ui_widget *w, void *d) { (void)d; if (ui_value(w) && write_list(ui_text(w))) ui_message(app, "Not saved", "That file cannot be written."); }
static void save_list(ui_widget *w, void *d) { (void)w; (void)d; ui_file_dialog(app, 1, dir_last[0] ? dir_last : home, "playlist.m3u", saved, 0); }
static void open_address(const char *u)
{
    int from = npl;
    char full[1024];
    snprintf(full, sizeof full, "%s%s", strstr(u, "://") ? "" : "http://", u);
    add_any(full, 0);
    added(from, 1);
}
static void address_given(ui_widget *w, void *d) { (void)d; if (ui_text(w)[0]) open_address(ui_text(w)); ui_set_visible(address, 0); }
static void ask_address(ui_widget *w, void *d) { (void)w; (void)d; ui_set_visible(address, 1); ui_focus(addr); ui_field_select(addr, 0, -1); }
static struct { char *name, *url; } radio[24];
static int nradio;
static void tune(ui_widget *w, void *d)
{
    int i = (int)(long)d, from = npl;
    (void)w;
    for (int k = 0; k < npl; k++) if (!strcmp(pl[k].path, radio[i].url)) { failures = 0; go(k); return; }
    add(radio[i].url, radio[i].name, 0);
    added(from, 1);
}
static void radios(const char *path)              /* a list of stations: "#EXTINF:0,name", then the address */
{
    char *t = slurp(path), name[100] = "";
    for (char *l = t ? strtok(t, "\r\n") : 0; l; l = strtok(0, "\r\n")) {
        char *c = strchr(l, ',');
        if (!strncmp(l, "#EXTINF:", 8) && c) ascii(name, sizeof name, c + 1);
        else if (is_url(l) && nradio < 24) {
            radio[nradio].name = strdup(name[0] ? name : l); radio[nradio].url = strdup(l);
            ui_item(menu_radio, radio[nradio].name, 0, tune, (void *)(long)nradio);
            nradio++; name[0] = 0;
        }
    }
    free(t);
}
static void choose(ui_widget *w, void *d)
{
    (void)w;
    preset = (int)(long)d;
    hot = B_NONE;
    eq.pre = presets[preset].pre; eq.on = 1;
    memcpy(eq.band, presets[preset].b, sizeof eq.band);
    engine_eq(&eq);
    draw_eq();
}
static void drop_menu(ui_widget *w, void *d) { under(d, w); }
static void show_parts(void)
{
    ui_set_visible(eqw, show_eq);
    ui_set_visible(list, show_pl);
}

/* ---- Input. */
static void pressed(int id)
{
    switch (id) {
    case B_PREV: failures = 0; step(-1); break;
    case B_PLAY: failures = 0; press_play(); break;
    case B_PAUSE: press_pause(); break;
    case B_STOP: engine_stop(); break;
    case B_NEXT: failures = 0; { int i = after(1); if (i < 0) i = 0; go(i); } break;
    case B_OPEN: add_file(0, 0); break;
    case B_SHUF: shuffle = !shuffle; break;
    case B_REP: repeat = (repeat + 1) % 3; break;
    case B_EQ: show_eq = !show_eq; show_parts(); break;
    case B_PL: show_pl = !show_pl; show_parts(); break;
    case B_TIME: left_time = !left_time; break;
    case B_ON: eq.on = !eq.on; engine_eq(&eq); draw_eq(); break;
    case B_PRESET: { int x, y, w, h; pic_t p = pic_of(eqw); ui_bounds(eqw, &x, &y, &w, &h); ui_popup(menu_pre, x + w - (int)(148 * p.k), y + (int)(38 * p.k)); break; }
    }
    engine_state(&st);
    draw_buttons();
}
static void set_volume(int v) { vol = within(v, 0, 100); engine_volume(vol, bal); draw_levels(); }
static double ratio(const spot_t *s, double x) { double f = s ? (x - s->x0) / (s->x1 - s->x0) : 0; return f < 0 ? 0 : f > 1 ? 1 : f; }
static void drag(double x, double y)              /* the slider held follows the pointer */
{
    const spot_t *s = spot_of(dspot, nd, held);
    if (held == B_VOL) set_volume((int)lround(ratio(s, x) * 100));
    else if (held == B_BAL) { bal = (int)lround(ratio(s, x) * 200 - 100); if (abs(bal) < 8) bal = 0; engine_volume(vol, bal); draw_levels(); }
    else if (held == B_SEEK) { seeking = ratio(s, x); draw_seek(); }
    else if (held >= B_PRE && held <= B_BAND + NBAND - 1) {
        float v = db(((EQ_Y0 + EQ_Y1) / 2.0 - y) * 40 / (EQ_Y1 - EQ_Y0));
        if (fabsf(v) < 1) v = 0;
        if (held == B_PRE) eq.pre = v; else eq.band[held - B_BAND] = v;
        preset = -1;
        engine_eq(&eq);
        draw_eq();
    }
}
static void canvas_event(ui_widget *w, const ui_event *e, void *d)
{
    static int down;
    int is_eq = d != 0, was = hot;
    if (e->type == UI_EV_SIZE) { if (is_eq) draw_eq(); else draw_deck(); return; }
    if (e->type != UI_EV_POINTER) return;
    pic_t p = pic_of(w);
    double x = e->x / p.k, y = e->y / p.k;
    int left = e->buttons & UI_MB_LEFT;
    if (e->wheel) { set_volume(vol - 4 * e->wheel); return; }
    if (!held) hot = is_eq ? spot_at(espot, ne, x, y) : spot_at(dspot, nd, x, y);
    if (left && !down) {
        held = hot;
        if (held >= B_VOL && held != B_ON && held != B_PRESET) drag(x, y);
    } else if (left && held) drag(x, y);
    else if (!left && down) {
        int h = held;
        held = 0;
        if (h == B_SEEK) { engine_seek(seeking * st.len); seeking = -1; engine_state(&st); draw_seek(); }
        else if (h && h == (is_eq ? spot_at(espot, ne, x, y) : spot_at(dspot, nd, x, y))) pressed(h);
    }
    down = left;
    if (hot != was || held) { if (is_eq) draw_eq(); else { draw_buttons(); draw_levels(); draw_seek(); } }
}
static int hotkey(int k)                          /* -> 1: taken */
{
    switch (k) {
    case 'z': pressed(B_PREV); break;
    case 'x': pressed(B_PLAY); break;
    case 'c': case ' ': pressed(B_PAUSE); break;
    case 'v': pressed(B_STOP); break;
    case 'b': pressed(B_NEXT); break;
    case 's': pressed(B_SHUF); break;
    case 'r': pressed(B_REP); break;
    case 'l': add_file(0, 0); break;
    case 'e': pressed(B_EQ); break;
    case '+': set_volume(vol + 5); break;
    case '-': set_volume(vol - 5); break;
    case UI_KEY_LEFT: engine_seek(st.pos - 5); break;
    case UI_KEY_RIGHT: engine_seek(st.pos + 5); break;
    case UI_KEY_DEL: remove_row(0, 0); break;
    default: return 0;
    }
    return 1;
}
static void themed(ui_widget *w, void *d) { (void)w; (void)d; colours(); ui_set_size(deck, 0, DECK_H); draw_deck(); draw_eq(); }

/* ---- One player at a time: ~/.music/open holds what a second one was given. */
static void hand_over_read(void)
{
    char got[600];
    if (access(kept("open"), F_OK)) return;
    snprintf(got, sizeof got, "%s", kept("open.got"));
    if (rename(kept("open"), got)) return;
    char *t = slurp(got), *save = 0;
    int from = npl;
    unlink(got);
    for (char *l = t ? strtok_r(t, "\n", &save) : 0; l; l = strtok_r(0, "\n", &save)) {
        char one[1024];                               /* (add_any uses strtok) */
        snprintf(one, sizeof one, "%s", l);
        add_any(one, 0);
    }
    free(t);
    if (npl > from) added(from, 1);
}
static int hand_over(int n, char **what)          /* -> 1: the one that runs took them */
{
    if (access(kept("running"), F_OK)) return 0;
    FILE *f = fopen(kept("open.new"), "w");
    for (int i = 0; f && i < n; i++) {
        char full[1024], cwd[512];
        if (is_url(what[i]) || what[i][0] == '/' || !getcwd(cwd, sizeof cwd)) snprintf(full, sizeof full, "%s", what[i]);
        else snprintf(full, sizeof full, "%s/%s", cwd, what[i]);
        fprintf(f, "%s\n", full);
    }
    if (!f || fclose(f) || rename(kept("open.new"), kept("open"))) return 0;
    for (int i = 0; i < 20; i++) { usleep(100000); if (access(kept("open"), F_OK)) return 1; }
    unlink(kept("open"));                             /* (nobody: it ended without saying so) */
    return 0;
}

/* ---- The loop: the window's input from a thread, and 30 looks a second. */
static ui_event q[64];
static int nq, gone;
static pthread_mutex_t qmu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t qfull = PTHREAD_COND_INITIALIZER, qfree = PTHREAD_COND_INITIALIZER;
static void *waiter(void *a)
{
    for (;;) {
        ui_event ev[64];
        int n = ui_wait(app, ev, 64);
        pthread_mutex_lock(&qmu);
        while (nq) pthread_cond_wait(&qfree, &qmu);
        if (n < 0) gone = 1; else { memcpy(q, ev, (size_t)n * sizeof *q); nq = n; }
        pthread_cond_signal(&qfull);
        pthread_mutex_unlock(&qmu);
        if (n < 0) return a;
    }
}
static void tick(int n)
{
    estate_t was = st;
    float now[NSPEC];
    static int still;
    follow();
    engine_spectrum(now);
    int moves = 0;
    for (int i = 0; i < NSPEC; i++) {
        bars[i] = now[i] > bars[i] ? now[i] : fmaxf(now[i], bars[i] - 0.06f);
        caps[i] = bars[i] > caps[i] ? bars[i] : fmaxf(bars[i], caps[i] - 0.012f);
        moves |= caps[i] > 0;
    }
    still = moves || st.state == E_OPENING || st.buffering || was.state != st.state ? 0 : still + 1;
    int sec = (int)st.pos != (int)was.pos || was.len != st.len;
    if (still < 2 || sec || n % 15 == 0) draw_display(st.state == E_PLAYING);
    if (was.state != st.state || was.kbps != st.kbps || was.khz10 != st.khz10 || was.buffering != st.buffering || was.channels != st.channels) draw_info();
    if (was.state != st.state) { draw_buttons(); ui_dirty(list); }
    if (was.len != st.len) deck_spots();
    if ((sec || was.state != st.state) && seeking < 0) draw_seek();
    if (renamed) refresh();
    if (n % 15 == 0) hand_over_read();
}

static int plain(int n, char **what, int silent)  /* music -t: without a window */
{
    int bad = 0;
    engine_start(silent);
    engine_volume(100, 0);
    for (int i = 0; i < n; i++) {
        estate_t a, s;
        engine_state(&a);
        engine_play(what[i]);
        for (int said = 0;;) {
            usleep(50000);
            engine_state(&s);
            if (s.state == E_PLAYING && !said) { printf("music: %s: %s, %d.%d kHz, %d channels, %d kbps, %.1f s: %s\n", what[i], s.codec, s.khz10 / 10, s.khz10 % 10, s.channels, s.kbps, s.len, s.title); fflush(stdout); said = 1; }
            if (s.ended != a.ended) break;
            if (s.failed != a.failed) { printf("music: %s: %s\n", what[i], s.why); bad = 1; break; }
        }
    }
    if (!silent) usleep(400000);
    return bad;
}

int main(int argc, char **argv)
{
    static const char *const titles[] = { "#", "Song", "Length" };
    static const int widths[] = { 6, 0, 8 };
    int silent = argc > 1 && !strcmp(argv[1], "-n");
    signal(SIGPIPE, SIG_IGN);
    if (argc > 1 && (silent || !strcmp(argv[1], "-t"))) return plain(argc - 2, argv + 2, silent);
    snprintf(home, sizeof home, "%s", getenv("HOME") ? getenv("HOME") : "/");
    mkdir(kept(""), 0700);
    if (hand_over(argc - 1, argv + 1)) return 0;
    if (!(app = ui_app_new("Music"))) { printf("music: no desktop (music -t FILE plays without a window)\n"); return 1; }
    FILE *f = fopen(kept("running"), "w");
    if (f) fclose(f);
    srand((unsigned)time(0));
    load_settings();
    int was = cur;
    add_any(kept("playlist.m3u"), 0);
    if (!npl) { char p[600]; snprintf(p, sizeof p, "%s/Music", home); add_any(p, 0); }
    if (!npl) add_any(SONGS, 0);
    cur = was >= 0 && was < npl ? was : npl ? 0 : -1;
    int from = npl;
    for (int i = 1; i < argc; i++) add_any(argv[i], 0);

    ui_widget *root = ui_root(app), *row;
    colours();
    deck = ui_canvas(root, canvas_event, 0); ui_set_size(deck, 0, DECK_H); ui_set_stretch(deck, 0);
    eqw = ui_canvas(root, canvas_event, (void *)1); ui_set_size(eqw, 0, EQ_H); ui_set_stretch(eqw, 0);
    list = ui_list(root, 3, titles, play_row, 0);
    ui_list_widths(list, widths);
    ui_set_stretch(list, 1);
    address = ui_box(root, UI_ROW, 8, 8);
    ui_label(address, "Address");
    addr = ui_field(address, "https://", address_given, 0);
    ui_set_stretch(addr, 1);
    ui_set_visible(address, 0);
    row = ui_box(root, UI_ROW, 8, 8);
    menu_add = ui_menu(app, 0, "Add");
    ui_item(menu_add, "A song or a playlist...", 0, add_file, 0);
    ui_item(menu_add, "All the songs of a song's folder...", 0, add_file, (void *)1);
    ui_item(menu_add, "All of my Music folder", 0, add_music, 0);
    if (!access(SONGS, R_OK)) ui_item(menu_add, "The songs that came with SIEOS", 0, add_songs, 0);
    menu_radio = ui_menu(app, 0, "Radio");
    ui_item(menu_radio, "An address...", 0, ask_address, 0);
    ui_separator(menu_radio);
    radios("/lib/music/radios.m3u");
    radios(kept("radios.m3u"));
    menu_list = ui_menu(app, 0, "List");
    ui_item(menu_list, "Sort by name", 0, sort_all, 0);
    ui_item(menu_list, "Save as...", 0, save_list, 0);
    ui_item(menu_list, "Empty it", 0, clear_all, 0);
    menu_pre = ui_menu(app, 0, "Presets");
    for (size_t i = 0; i < sizeof presets / sizeof *presets; i++) ui_item(menu_pre, presets[i].name, 0, choose, (void *)(long)i);
    ui_button(row, "Add", drop_menu, menu_add);
    ui_button(row, "Remove", remove_row, 0);
    ui_button(row, "List", drop_menu, menu_list);
    ui_button(row, "Radio", drop_menu, menu_radio);
    total = ui_label(row, "");
    ui_set_menu(list, menu_list);
    ui_on_theme(app, themed, 0);
    show_parts();

    if (engine_start(0)) return 1;
    engine_volume(vol, bal);
    engine_eq(&eq);
    pthread_t t;
    pthread_create(&t, 0, looker, 0);
    pthread_create(&t, 0, waiter, 0);
    refresh();
    ui_set_value(list, cur);
    ui_focus(list);
    if (from < npl) added(from, 1);

    for (int n = 0; !ui_done(app); ) {
        static int64_t next;
        struct timespec ts;
        ui_event ev[64];
        clock_gettime(CLOCK_REALTIME, &ts);
        int64_t now = (int64_t)ts.tv_sec * 1000000000 + ts.tv_nsec;
        if (next < now - 500000000 || next > now + 500000000) next = now;
        pthread_mutex_lock(&qmu);
        ts.tv_sec = next / 1000000000; ts.tv_nsec = next % 1000000000;
        while (!nq && !gone && now < next && !pthread_cond_timedwait(&qfull, &qmu, &ts)) ;
        int k = nq, end = gone;
        memcpy(ev, q, (size_t)k * sizeof *ev);
        nq = 0;
        pthread_cond_signal(&qfree);
        pthread_mutex_unlock(&qmu);
        for (int i = 0; i < k; i++)
            if (ev[i].type != UI_EV_KEY || !(ui_has_focus(list) || ui_has_focus(deck) || ui_has_focus(eqw)) || !hotkey(ev[i].key)) ui_dispatch(app, &ev[i], 1);
        if (end) break;
        clock_gettime(CLOCK_REALTIME, &ts);
        if ((int64_t)ts.tv_sec * 1000000000 + ts.tv_nsec >= next) { tick(n++); next += 33333333; }
        ui_flush(app);
    }
    save_settings();
    write_list(kept("playlist.m3u"));
    unlink(kept("running"));
    engine_stop();
    usleep(100000);
    _exit(0);                                         /* (the threads end with it) */
}
