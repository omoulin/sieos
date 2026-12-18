/*
 * engine.c - The music player's sound: one thread takes a song (a file, or
 * a stream of net.c's), FFmpeg's decoder turns it into samples, they are
 * brought to 48 kHz stereo (swresample), go through the equalizer (a
 * preamplifier and ten peaking filters), the balance and the volume, then
 * to the audio server.
 *
 *   file / net.c ──► demuxer ──► decoder ──► 48 kHz ──► equalizer ──► volume ──► AUDIO_WRITE
 *                                                                        └──► the last 1.4 s, for the spectrum
 *
 * The server says how much of ours is still to be heard (w[2]): the thread
 * stays LEAD ahead, so a change of volume is heard at once, and the place
 * shown is the one heard. The next song starts in the same stream: no gap.
 *
 * Part of SIEOS. (c) Olivier Moulin. SPDX-License-Identifier: GPL-3.0-only
 */
#include <errno.h>
#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>
#include <unistd.h>
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/opt.h>
#include <libswresample/swresample.h>
#include <sieos/sieos.h>
#include "music.h"

#define CHUNK 960                                 /* 20 ms at a time ... */
#define FIRST 4800                                /* ... but 100 ms first: the next ones then have the time to come */
#define LEAD  (RATE / 5)                          /* frames kept ahead of what is heard: 200 ms */
#define HIST  65536                               /* (a power of two) */
enum { OP_WRITE = 1, OP_KEY = 5, KEY_PLAY = 0x44 };   /* AUDIO_WRITE, AUDIO_KEY, MK_PLAY (mk/proto.h) */

const int eq_hz[NBAND] = { 60, 170, 310, 600, 1000, 3000, 6000, 12000, 14000, 16000 };
static const double eq_q[NBAND] = { 1.0, 1.3, 1.5, 1.6, 1.2, 1.1, 1.4, 3.0, 4.5, 4.0 };

typedef struct {                                  /* a song open */
    AVFormatContext *f;
    AVIOContext *io;
    AVCodecContext *c;
    SwrContext *sw;
    FILE *file;
    net_t *net;
    int st;
    double len, start;
} song_t;

static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t cv = PTHREAD_COND_INITIALIZER;
static estate_t S;                                /* (mu) */
static char want[1024];                           /* (mu) what to play; changed counts the requests */
static unsigned changed;
static double seek_to = -1;                       /* (mu) */
static int paused;
static eq_t eq;
static float vol_l = 1, vol_r = 1;
static net_t *cur_net;                            /* (mu) to cancel its waits */
static int mute;                                  /* engine_start(1) */
static float hist[HIST];                          /* what was sent, mono */
static int64_t sent, queued;                      /* (mu) frames sent; of them, not yet heard */
static int64_t queued_at;                         /* (mu) the clock then, ns */

static int64_t now(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000000000 + t.tv_nsec;
}
static int64_t ahead(void)                        /* (mu) frames sent and not yet heard */
{
    int64_t q = queued - (now() - queued_at) * RATE / 1000000000;
    return q < 0 ? 0 : q;
}

/* ---- The equalizer: peaking filters (Audio EQ Cookbook), in series. */
typedef struct { double b0, b1, b2, a1, a2; } bq_t;
static bq_t peak(double hz, double q, double db)
{
    double A = pow(10, db / 40), w = 2 * M_PI * hz / RATE, al = sin(w) / (2 * q), a0 = 1 + al / A;
    return (bq_t){ (1 + al * A) / a0, -2 * cos(w) / a0, (1 - al * A) / a0, -2 * cos(w) / a0, (1 - al / A) / a0 };
}
double eq_gain(const eq_t *e, double hz)
{
    double w = 2 * M_PI * hz / RATE, db = e->pre;
    for (int i = 0; i < NBAND; i++) {
        bq_t k = peak(eq_hz[i], eq_q[i], e->band[i]);
        double c1 = cos(w), c2 = cos(2 * w), s1 = sin(w), s2 = sin(2 * w);
        double nr = k.b0 + k.b1 * c1 + k.b2 * c2, ni = k.b1 * s1 + k.b2 * s2, dr = 1 + k.a1 * c1 + k.a2 * c2, di = k.a1 * s1 + k.a2 * s2;
        db += 10 * log10((nr * nr + ni * ni) / (dr * dr + di * di));
    }
    return db;
}
static void equalize(float *x, int n)             /* stereo, in place */
{
    static bq_t f[NBAND];
    static double z[NBAND][2][2];
    static eq_t had;
    static float g = 1, gl, gr;                   /* (moved towards their new values: no click) */
    pthread_mutex_lock(&mu);
    eq_t e = eq;
    float tl = vol_l, tr = vol_r;
    pthread_mutex_unlock(&mu);
    if (memcmp(&e, &had, sizeof e)) {
        for (int i = 0; i < NBAND; i++) f[i] = peak(eq_hz[i], eq_q[i], e.on ? e.band[i] : 0);
        had = e;
    }
    float tg = e.on ? powf(10, e.pre / 20) : 1;
    for (int i = 0; i < NBAND; i++) {
        if (!e.on || fabsf(e.band[i]) < 0.05f) { memset(z[i], 0, sizeof z[i]); continue; }
        for (int c = 0; c < 2; c++) {
            double z1 = z[i][c][0], z2 = z[i][c][1];
            const bq_t k = f[i];
            for (int j = c; j < 2 * n; j += 2) {
                double v = x[j], y = k.b0 * v + z1;
                z1 = k.b1 * v - k.a1 * y + z2; z2 = k.b2 * v - k.a2 * y;
                x[j] = (float)y;
            }
            z[i][c][0] = z1; z[i][c][1] = z2;
        }
    }
    for (int j = 0; j < n; j++) {
        g += (tg - g) * 0.004f; gl += (tl - gl) * 0.004f; gr += (tr - gr) * 0.004f;
        for (int c = 0; c < 2; c++) {
            float v = x[2 * j + c] * g, a = fabsf(v);
            if (a > 0.9f) v = copysignf(0.9f + 0.1f * tanhf((a - 0.9f) * 10), v);   /* (too loud: bent, not cut) */
            x[2 * j + c] = v * (c ? gr : gl);
        }
    }
}

/* ---- To the server. -> 0; 1: another song was asked for; a media key; < 0: no sound card */
static unsigned serving;                          /* the request being played */
static int send(float *x, int n)
{
    static int16_t out[2 * FIRST];
    equalize(x, n);
    for (int i = 0; i < 2 * n; i++) { float v = x[i] * 32767; out[i] = (int16_t)lrintf(v > 32767 ? 32767 : v < -32768 ? -32768 : v); }
    for (int at = 0; at < n; ) {
        pthread_mutex_lock(&mu);
        int64_t a = ahead();
        while (paused && changed == serving && seek_to < 0) pthread_cond_wait(&cv, &mu);   /* (then on from here) */
        int other = changed != serving || seek_to >= 0;
        pthread_mutex_unlock(&mu);
        if (other) return 1;
        if (a > LEAD) { usleep((useconds_t)((a - LEAD) * 1000000 / RATE) + 500); continue; }
        sieos_msg_t m = { .w = { OP_WRITE }, .sbuf = out + 2 * at, .slen = (size_t)(n - at) * 4 };
        long r = n - at;
        if (!mute) {
            if ((r = sieos_call("audio", &m)) < 0) return (int)r;
            if (m.w[1]) return (int)m.w[1];
            r /= 4;
        }
        pthread_mutex_lock(&mu);
        for (int i = at; i < at + r; i++) hist[sent++ & (HIST - 1)] = (x[2 * i] + x[2 * i + 1]) / 2;
        queued = mute ? a + r : (int64_t)m.w[2] / 4;
        queued_at = now();
        pthread_mutex_unlock(&mu);
        at += (int)r;
    }
    return 0;
}

/* ---- A song. */
static int rd(void *o, uint8_t *b, int n)
{
    song_t *s = o;
    int r = s->net ? net_read(s->net, b, n) : (int)fread(b, 1, (size_t)n, s->file);
    return r > 0 ? r : r < 0 ? AVERROR_EXIT : AVERROR_EOF;
}
static int64_t sk(void *o, int64_t at, int how)
{
    song_t *s = o;
    if (how == AVSEEK_SIZE) {
        long was = ftell(s->file);
        fseek(s->file, 0, SEEK_END);
        long n = ftell(s->file);
        fseek(s->file, was, SEEK_SET);
        return n;
    }
    return fseek(s->file, at, how & ~AVSEEK_FORCE) ? -1 : ftell(s->file);
}
static void song_close(song_t *s)
{
    swr_free(&s->sw);
    avcodec_free_context(&s->c);
    if (s->f) avformat_close_input(&s->f);
    if (s->io) { av_freep(&s->io->buffer); avio_context_free(&s->io); }
    if (s->net) {
        pthread_mutex_lock(&mu); cur_net = cur_net == s->net ? 0 : cur_net; pthread_mutex_unlock(&mu);
        net_close_stream(s->net);
    }
    if (s->file) fclose(s->file);
    memset(s, 0, sizeof *s);
}
static const char *tag(song_t *s, const char *k)
{
    AVDictionaryEntry *e = av_dict_get(s->f->metadata, k, 0, 0);
    if (!e) e = av_dict_get(s->f->streams[s->st]->metadata, k, 0, 0);   /* (Ogg has them there) */
    return e && e->value[0] ? e->value : 0;
}
static void name_of(song_t *s, const char *what, char *t, size_t cap)
{
    const char *a = tag(s, "artist"), *n = tag(s, "title"), *b = strrchr(what, '/');
    if (n) snprintf(t, cap, "%s%s%s", a ? a : "", a ? " - " : "", n);
    else {
        snprintf(t, cap, "%s", b && b[1] ? b + 1 : what);
        char *dot = strrchr(t, '.');
        if (dot && dot > t && strlen(dot) <= 5) *dot = 0;
    }
}
/* what opened, or why it cannot be -> 0 */
static int song_open(song_t *s, const char *what, char *why, size_t cap)
{
    const AVCodec *dec = 0;
    const AVInputFormat *fmt = 0;
    memset(s, 0, sizeof *s);
    if (!strncmp(what, "http://", 7) || !strncmp(what, "https://", 8)) {
        if (!(s->net = net_open(what, why, cap))) return -1;
        pthread_mutex_lock(&mu); cur_net = s->net; pthread_mutex_unlock(&mu);
        const char *t = net_type(s->net);             /* (a radio comes in the middle of a song: said, not guessed) */
        if (strstr(t, "aac")) fmt = av_find_input_format("aac");
        else if (!strncasecmp(t, "audio/mpeg", 10) && net_name(s->net)[0]) fmt = av_find_input_format("mp3");
        else if (!strncmp(t, "text/html", 9)) { snprintf(why, cap, "a web page, not a sound"); return -1; }
    } else if (!(s->file = fopen(what, "rb"))) { snprintf(why, cap, "%s", strerror(errno)); return -1; }
    uint8_t *b = av_malloc(32768);
    s->io = b ? avio_alloc_context(b, 32768, 0, s, rd, 0, s->file ? sk : 0) : 0;
    if (!s->io || !(s->f = avformat_alloc_context())) { snprintf(why, cap, "no memory"); return -1; }
    s->f->pb = s->io;
    s->f->flags |= AVFMT_FLAG_CUSTOM_IO;
    if (s->net) { s->f->probesize = 65536; s->f->max_analyze_duration = AV_TIME_BASE; }
    if (avformat_open_input(&s->f, 0, fmt, 0) < 0) { s->f = 0; snprintf(why, cap, "not a sound this player knows"); return -1; }
    if (avformat_find_stream_info(s->f, 0) < 0 || (s->st = av_find_best_stream(s->f, AVMEDIA_TYPE_AUDIO, -1, -1, &dec, 0)) < 0 || !dec ||
        !(s->c = avcodec_alloc_context3(dec)) || avcodec_parameters_to_context(s->c, s->f->streams[s->st]->codecpar) < 0) {
        snprintf(why, cap, "no sound this player knows in it");
        return -1;
    }
    AVStream *st = s->f->streams[s->st];
    for (unsigned i = 0; i < s->f->nb_streams; i++) if ((int)i != s->st) s->f->streams[i]->discard = AVDISCARD_ALL;
    s->c->pkt_timebase = st->time_base;
    if (avcodec_open2(s->c, dec, 0) < 0) { snprintf(why, cap, "cannot decode it"); return -1; }
    s->len = s->net ? 0 : s->f->duration > 0 ? (double)s->f->duration / AV_TIME_BASE : st->duration > 0 ? (double)st->duration * av_q2d(st->time_base) : 0;
    s->start = st->start_time != AV_NOPTS_VALUE ? (double)st->start_time * av_q2d(st->time_base) : 0;
    return 0;
}
/* The converter for a frame's rate, channels and samples (a radio may change them). */
static int converter(song_t *s, const AVFrame *f)
{
    static AVChannelLayout two = AV_CHANNEL_LAYOUT_STEREO;
    static int rate, fmt, ch;
    if (s->sw && rate == f->sample_rate && fmt == f->format && ch == f->ch_layout.nb_channels) return 0;
    swr_free(&s->sw);
    AVChannelLayout in;
    if (f->ch_layout.order == AV_CHANNEL_ORDER_UNSPEC) av_channel_layout_default(&in, f->ch_layout.nb_channels);
    else av_channel_layout_copy(&in, &f->ch_layout);
    int e = swr_alloc_set_opts2(&s->sw, &two, AV_SAMPLE_FMT_FLT, RATE, &in, f->format, f->sample_rate, 0, 0);
    if (in.nb_channels == 1) { double m[2] = { 1, 1 }; swr_set_matrix(s->sw, m, 1); }   /* (one channel: as loud in both) */
    av_channel_layout_uninit(&in);
    rate = f->sample_rate; fmt = f->format; ch = f->ch_layout.nb_channels;
    return e < 0 || swr_init(s->sw) < 0 ? -1 : 0;
}
int song_probe(const char *path, double *len, char *title, size_t cap)
{
    song_t s;
    char why[96];
    int e = song_open(&s, path, why, sizeof why);
    if (!e) { *len = s.len; name_of(&s, path, title, cap); }
    song_close(&s);
    return e;
}

static void describe(song_t *s)                   /* (mu) */
{
    int64_t b = s->c->bit_rate > 0 ? s->c->bit_rate : s->f->bit_rate;
    S.kbps = (int)((b + 500) / 1000);
    S.khz10 = s->c->sample_rate / 100;
    S.channels = s->c->ch_layout.nb_channels;
    S.live = s->net && s->len <= 0;
    S.len = s->len;
    snprintf(S.codec, sizeof S.codec, "%s", s->c->codec_id == AV_CODEC_ID_PCM_S16LE ? "wav" : !strncmp(s->c->codec->name, "mp3", 3) ? "mp3" :
             !strncmp(s->c->codec->name, "pcm", 3) ? "pcm" : s->c->codec->name);
}

static int play(song_t *s, AVPacket *pk, AVFrame *fr)   /* -> 0: to its end; else as send */
{
    static float buf[2 * FIRST], conv[2 * 16384];
    static int n, some = CHUNK;                   /* (what a song ends with goes out with the next one's start: no gap) */
    int e, drain = 0, bad = 0;
    double at = 0, skip_to = -1;
    for (;;) {
        pthread_mutex_lock(&mu);
        while (paused && changed == serving && seek_to < 0) pthread_cond_wait(&cv, &mu);
        if (changed != serving) { pthread_mutex_unlock(&mu); n = 0; return 1; }
        double to = seek_to;
        seek_to = -1;
        pthread_mutex_unlock(&mu);
        if (to >= 0 && s->file) {
            int64_t ts = (int64_t)((to + s->start) / av_q2d(s->f->streams[s->st]->time_base));
            if (av_seek_frame(s->f, s->st, ts, AVSEEK_FLAG_BACKWARD) >= 0) {
                avcodec_flush_buffers(s->c);
                swr_free(&s->sw);
                n = drain = 0;
                at = to; skip_to = to;
            }
        }
        if (s->net) {
            char t[256];
            if (net_title(s->net, t, sizeof t) && t[0]) { pthread_mutex_lock(&mu); snprintf(S.title, sizeof S.title, "%s", t); pthread_mutex_unlock(&mu); }
            if (net_ready(s->net) < 2048 && !net_over(s->net)) {   /* the network is late: wait for a second of it */
                int64_t until = now() + 15000000000;
                int enough = S.kbps > 0 ? S.kbps * 125 : 16000;
                pthread_mutex_lock(&mu); S.buffering = 1; pthread_mutex_unlock(&mu);
                while (net_ready(s->net) < enough && !net_over(s->net) && now() < until) {
                    usleep(20000);
                    pthread_mutex_lock(&mu); int other = changed != serving; pthread_mutex_unlock(&mu);
                    if (other) { n = 0; return 1; }
                }
                pthread_mutex_lock(&mu); S.buffering = 0; pthread_mutex_unlock(&mu);
            }
        }
        if (!drain) {
            e = av_read_frame(s->f, pk);
            if (e < 0) { drain = 1; avcodec_send_packet(s->c, 0); }
            else {
                if (pk->stream_index == s->st && avcodec_send_packet(s->c, pk) < 0 && ++bad > 200) { av_packet_unref(pk); return -EIO; }
                av_packet_unref(pk);
            }
        }
        for (;;) {
            e = avcodec_receive_frame(s->c, fr);
            int last = e == AVERROR_EOF;              /* (then what the converter still holds) */
            if (e < 0 && !last) break;
            bad = 0;
            if (!last && converter(s, fr)) { av_frame_unref(fr); return -EIO; }
            if (!last && fr->best_effort_timestamp != AV_NOPTS_VALUE && !s->net)
                at = (double)fr->best_effort_timestamp * av_q2d(s->f->streams[s->st]->time_base) - s->start;
            int in = last ? 0 : fr->nb_samples;
            const uint8_t **src = last ? 0 : (const uint8_t **)fr->extended_data;
            while (s->sw) {                           /* (a frame longer than conv comes out in pieces) */
                uint8_t *dst = (uint8_t *)conv;
                int k = swr_convert(s->sw, &dst, 16384, src, in);
                if (k <= 0) break;
                in = 0;
                for (int i = 0; i < k; i++) {
                    at += 1.0 / RATE;
                    if (at < skip_to) continue;       /* (a seek lands before the place asked for) */
                    buf[2 * n] = conv[2 * i]; buf[2 * n + 1] = conv[2 * i + 1];
                    if (++n == 1) { pthread_mutex_lock(&mu); some = ahead() > CHUNK ? CHUNK : FIRST; pthread_mutex_unlock(&mu); }
                    if (n < some) continue;
                    n = 0;
                    if ((e = send(buf, some))) {
                        av_frame_unref(fr);
                        if (e != 1) return e;
                        goto next;                    /* another song, or another place in this one */
                    }
                    pthread_mutex_lock(&mu);
                    S.pos = at - (double)ahead() / RATE;
                    if (S.pos < 0) S.pos = 0;
                    if (s->net && s->c->bit_rate > 0) S.kbps = (int)((s->c->bit_rate + 500) / 1000);
                    pthread_mutex_unlock(&mu);
                }
            }
            av_frame_unref(fr);
            if (!last) continue;
            if (n >= CHUNK && (e = send(buf, n)) != 0) { n = 0; return e; }
            if (n >= CHUNK) n = 0;
            return 0;
        }
    next:;
    }
}

static void *engine(void *arg)
{
    AVPacket *pk = av_packet_alloc();
    AVFrame *fr = av_frame_alloc();
    static song_t s;
    char what[1024], why[96];
    (void)arg;
    for (;;) {
        pthread_mutex_lock(&mu);
        while (changed == serving) pthread_cond_wait(&cv, &mu);
        serving = changed;
        snprintf(what, sizeof what, "%s", want);
        pthread_mutex_unlock(&mu);
        if (!what[0]) continue;
        why[0] = 0;
        int e = song_open(&s, what, why, sizeof why);
        if (!e) {
            pthread_mutex_lock(&mu);
            describe(&s);
            name_of(&s, what, S.title, sizeof S.title);
            if (s.net && net_name(s.net)[0]) { snprintf(S.station, sizeof S.station, "%s", net_name(s.net)); snprintf(S.title, sizeof S.title, "%s", S.station); }
            if (changed == serving) S.state = paused ? E_PAUSED : E_PLAYING;
            pthread_mutex_unlock(&mu);
            e = play(&s, pk, fr);
            if (e < 0) snprintf(why, sizeof why, "%s", e == -ESRCH || e == -ENOENT ? "no sound card" : "it broke off");
        }
        int radio = s.net && s.len <= 0;
        song_close(&s);
        pthread_mutex_lock(&mu);
        if (changed == serving) {                 /* (else another was asked for: its state is set already) */
            if (e > 1) S.key = e;
            else if (e < 0 || (radio && !e)) { S.failed++; snprintf(S.why, sizeof S.why, "%s", why[0] ? why : "the stream ended"); }
            else if (!e) S.ended++;
            S.state = E_STOPPED;
        }
        pthread_mutex_unlock(&mu);
    }
    return 0;
}

/* ---- The calls. */
int engine_start(int silent)
{
    pthread_t t;
    mute = silent;
    av_log_set_level(AV_LOG_QUIET);
    queued_at = now();
    return pthread_create(&t, 0, engine, 0);
}
static void ask(const char *what)
{
    pthread_mutex_lock(&mu);
    snprintf(want, sizeof want, "%s", what);
    changed++;
    seek_to = -1; paused = 0;
    S.state = what[0] ? E_OPENING : E_STOPPED;
    S.pos = S.len = 0; S.kbps = S.khz10 = S.channels = S.live = S.buffering = S.key = 0;
    S.title[0] = S.station[0] = S.codec[0] = 0;
    if (cur_net) net_cancel(cur_net);
    pthread_cond_broadcast(&cv);
    pthread_mutex_unlock(&mu);
}
static void *let_go(void *a)                      /* a media key may hold our write: "play" lets it go */
{
    sieos_msg_t m = { .w = { OP_KEY, KEY_PLAY } };
    sieos_call("audio", &m);
    return a;
}
static void unhold(void)
{
    pthread_mutex_lock(&mu);
    int held = !mute && S.state == E_PLAYING && !S.buffering && now() - queued_at > 1500000000;
    pthread_mutex_unlock(&mu);
    if (held) let_go(0);
}
void engine_play(const char *what) { unhold(); ask(what); }
void engine_stop(void) { unhold(); ask(""); }
void engine_pause(int on)
{
    if (!on) unhold();
    pthread_mutex_lock(&mu);
    if (S.state == E_PLAYING || S.state == E_PAUSED) { paused = on; S.state = on ? E_PAUSED : E_PLAYING; }
    pthread_cond_broadcast(&cv);
    pthread_mutex_unlock(&mu);
}
void engine_seek(double s)
{
    pthread_mutex_lock(&mu);
    if (!S.live && (S.state == E_PLAYING || S.state == E_PAUSED)) { seek_to = s < 0 ? 0 : s; S.pos = seek_to; }
    pthread_cond_broadcast(&cv);
    pthread_mutex_unlock(&mu);
}
void engine_volume(int vol, int bal)
{
    float v = (float)vol / 100;
    v *= v;                                       /* (as loud as it looks) */
    pthread_mutex_lock(&mu);
    vol_l = bal > 0 ? v * (float)(100 - bal) / 100 : v;
    vol_r = bal < 0 ? v * (float)(100 + bal) / 100 : v;
    pthread_mutex_unlock(&mu);
}
void engine_eq(const eq_t *e) { pthread_mutex_lock(&mu); eq = *e; pthread_mutex_unlock(&mu); }
void engine_state(estate_t *s) { pthread_mutex_lock(&mu); *s = S; pthread_mutex_unlock(&mu); }
void engine_key_taken(void) { pthread_mutex_lock(&mu); S.key = 0; pthread_mutex_unlock(&mu); }

/* ---- The spectrum of what is heard now: 2048 samples under a Hann window,
 * the strongest of each bar's frequencies (50 Hz to 16 kHz, evenly by ear),
 * 60 dB from bottom to top. */
void engine_spectrum(float *bars)
{
    enum { N = 2048 };
    static float re[N], im[N], win[N], cs[N / 2], sn[N / 2];
    if (!cs[0]) {
        for (int i = 0; i < N; i++) win[i] = 0.5f - 0.5f * cosf(2 * (float)M_PI * (float)i / N);
        for (int i = 0; i < N / 2; i++) { cs[i] = cosf(2 * (float)M_PI * (float)i / N); sn[i] = -sinf(2 * (float)M_PI * (float)i / N); }
    }
    pthread_mutex_lock(&mu);
    int64_t end = sent - ahead();
    int on = S.state == E_PLAYING && !S.buffering && now() - queued_at < 300000000;
    for (int i = 0; i < N; i++) re[i] = on && end - N + i >= 0 ? hist[(end - N + i) & (HIST - 1)] * win[i] : 0;
    pthread_mutex_unlock(&mu);
    memset(bars, 0, NSPEC * sizeof *bars);
    if (!on) return;
    memset(im, 0, sizeof im);
    for (int i = 1, j = 0; i < N; i++) {
        int b = N >> 1;
        for (; j & b; b >>= 1) j ^= b;
        j ^= b;
        if (i < j) { float t = re[i]; re[i] = re[j]; re[j] = t; }
    }
    for (int l = 2; l <= N; l <<= 1)
        for (int i = 0; i < N; i += l)
            for (int k = 0; k < l / 2; k++) {
                int a = i + k, b = a + l / 2, w = k * (N / l);
                float x = re[b] * cs[w] - im[b] * sn[w], y = re[b] * sn[w] + im[b] * cs[w];
                re[b] = re[a] - x; im[b] = im[a] - y; re[a] += x; im[a] += y;
            }
    for (int b = 0; b < NSPEC; b++) {
        double lo = 50 * pow(320, (double)b / NSPEC), hi = 50 * pow(320, (double)(b + 1) / NSPEC);
        int i0 = (int)(lo * N / RATE), i1 = (int)(hi * N / RATE);
        float m = 0;
        for (int i = i0 < 1 ? 1 : i0; i <= i1 && i < N / 2; i++) { float p = re[i] * re[i] + im[i] * im[i]; if (p > m) m = p; }
        float db = 10 * log10f(m / ((float)N * N / 16) + 1e-12f) + (float)b * 0.6f;   /* (music is weaker up there) */
        bars[b] = db < -60 ? 0 : db > 0 ? 1 : 1 + db / 60;
    }
}
