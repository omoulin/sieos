/*
 * net.c - A song or a radio from the network: http:// and https://, with
 * user/lib's client (http.c, tls.c, x509.c: the server's certificate
 * checked against /etc/ssl/roots), here over the C library's sockets. A
 * thread reads ahead into a ring. A radio that announces its titles puts
 * them in the sound itself (Icy-MetaInt): taken out here.
 *
 * Part of SIEOS. (c) Olivier Moulin. SPDX-License-Identifier: GPL-3.0-only
 */
#include <arpa/inet.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
#include <pthread.h>
#include <sys/random.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>
#include "mk.h"
#include "net.h"
#include "mk/crypto.h"
#include "music.h"

/* ---- What http.c and tls.c ask of SIEOS's library, from libposix. */
void wipe(void *p, size_t n) { volatile uint8_t *v = p; while (n--) *v++ = 0; }
int ct_equal(const void *a, const void *b, size_t n)
{
    const uint8_t *x = a, *y = b;
    uint8_t d = 0;
    for (size_t i = 0; i < n; i++) d |= x[i] ^ y[i];
    return d == 0;
}
long sys_random(void *buf, size_t n) { return getrandom(buf, n, 0); }
long net_info(net_info_t *in) { in->time = time(0); return 0; }
char *file_get(const char *path, size_t *len)
{
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    size_t cap = 1 << 18, n = 0, r;
    char *b = malloc(cap);
    while (b && (r = fread(b + n, 1, cap - n, f)) > 0)
        if ((n += r) == cap) { char *q = realloc(b, cap *= 2); if (!q) free(b); b = q; }
    fclose(f);
    *len = n;
    return b;
}
long strnum(const char *s)
{
    long v = 0;
    while (*s == ' ') s++;
    if (*s < '0' || *s > '9') return -1;
    for (; *s >= '0' && *s <= '9' && v < 1L << 50; s++) v = v * 10 + *s - '0';
    return v;
}
long net_resolve(const char *host, uint32_t *ip, unsigned ms)
{
    struct addrinfo hint = { .ai_family = AF_INET, .ai_socktype = SOCK_STREAM }, *a;
    (void)ms;
    if (getaddrinfo(host, 0, &hint, &a) || !a) return -ENOENT;
    *ip = ntohl(((struct sockaddr_in *)a->ai_addr)->sin_addr.s_addr);
    freeaddrinfo(a);
    return 0;
}
static long ready(long s, short what, unsigned ms)
{
    struct pollfd p = { .fd = (int)s, .events = what };
    int r = poll(&p, 1, (int)ms);
    return r > 0 ? 0 : r ? -errno : -ETIMEDOUT;
}
long net_connect(uint32_t ip, uint16_t port, unsigned ms)
{
    struct sockaddr_in a = { .sin_family = AF_INET, .sin_port = htons(port), .sin_addr.s_addr = htonl(ip) };
    int s = socket(AF_INET, SOCK_STREAM, 0), e = 0;
    socklen_t l = sizeof e;
    if (s < 0) return -errno;
    fcntl(s, F_SETFL, fcntl(s, F_GETFL) | O_NONBLOCK);
    if (connect(s, (struct sockaddr *)&a, sizeof a) && (errno != EINPROGRESS || (e = (int)-ready(s, POLLOUT, ms)) ||
        getsockopt(s, SOL_SOCKET, SO_ERROR, &e, &l) || e)) { close(s); return e ? -e : -ECONNREFUSED; }
    return s;
}
long net_send(long s, const void *buf, size_t n)
{
    for (size_t at = 0; at < n; ) {
        ssize_t r = send((int)s, (const char *)buf + at, n - at, MSG_NOSIGNAL);
        if (r > 0) { at += (size_t)r; continue; }
        long e = r < 0 && (errno == EAGAIN || errno == EINTR) ? ready(s, POLLOUT, 15000) : -EPIPE;
        if (e) return e;
    }
    return (long)n;
}
long net_recv(long s, void *buf, size_t n, unsigned ms)
{
    for (;;) {
        ssize_t r = recv((int)s, buf, n, 0);
        if (r >= 0) return r;
        if (errno != EAGAIN && errno != EINTR) return -errno;
        long e = ready(s, POLLIN, ms);
        if (e) return e;
    }
}
long net_close(long s) { return close((int)s); }

/* ---- The stream. */
#define CAP (512 << 10)
struct net {
    http_t h;
    uint8_t ring[CAP];
    size_t in, out;                               /* counts; in - out: waiting */
    int over, cancel, meta, left, fresh;          /* meta: sound bytes between two announcements; left: to the next */
    char title[256], name[128], type[64];
    pthread_t th;
    pthread_mutex_t mu;
    pthread_cond_t cv;
};

static void announced(net_t *n, char *b)          /* StreamTitle='Artist - Title';... */
{
    char *p = strstr(b, "StreamTitle='"), *e;
    if (!p || !((e = strstr(p += 13, "';")) || (e = strrchr(p, '\'')))) return;
    *e = 0;
    pthread_mutex_lock(&n->mu);
    if (strcmp(n->title, p)) { snprintf(n->title, sizeof n->title, "%s", p); n->fresh = 1; }
    pthread_mutex_unlock(&n->mu);
}
static int exactly(net_t *n, void *b, int len)
{
    for (int at = 0; at < len; ) {
        long r = http_read(&n->h, (char *)b + at, (size_t)(len - at));
        if (r <= 0) return -1;
        at += (int)r;
    }
    return 0;
}
static void *reader(void *arg)
{
    net_t *n = arg;
    static __thread uint8_t b[8192];
    for (;;) {
        if (n->meta && !n->left) {
            uint8_t l;
            char t[255 * 16 + 1];
            if (exactly(n, &l, 1) || exactly(n, t, l * 16)) break;
            t[l * 16] = 0;
            if (l) announced(n, t);
            n->left = n->meta;
        }
        size_t want = n->meta && (size_t)n->left < sizeof b ? (size_t)n->left : sizeof b;
        long r = http_read(&n->h, b, want);
        if (r <= 0) break;
        if (n->meta) n->left -= (int)r;
        pthread_mutex_lock(&n->mu);
        while (n->in - n->out > CAP - sizeof b && !n->cancel) pthread_cond_wait(&n->cv, &n->mu);
        int stop = n->cancel;
        for (long i = 0; i < r && !stop; i++) n->ring[n->in++ % CAP] = b[i];
        pthread_cond_broadcast(&n->cv);
        pthread_mutex_unlock(&n->mu);
        if (stop) break;
    }
    pthread_mutex_lock(&n->mu);
    n->over = 1;
    pthread_cond_broadcast(&n->cv);
    pthread_mutex_unlock(&n->mu);
    return 0;
}

static const char *reason(long e)
{
    return e == -ENOENT ? "no such address" : e == -ETIMEDOUT ? "no answer" : e == -ECONNREFUSED ? "refused" :
           e == -EINVAL ? "not an address" : e == -EPROTO ? "not a web server" : "cannot connect";
}
net_t *net_open(const char *url, char *why, size_t cap)
{
    net_t *n = calloc(1, sizeof *n);
    char v[64];
    if (!n) return 0;
    long e = http_request(&n->h, "GET", url, "Icy-MetaData: 1\r\n", 0, 0, 0, 10000);
    if (e < 0 || n->h.status != 200) {
        if (e < 0) snprintf(why, cap, "%s", reason(e)); else snprintf(why, cap, "the server says %d", n->h.status);
        if (e >= 0) http_close(&n->h);
        free(n);
        return 0;
    }
    if (http_header(&n->h, "icy-metaint", v, sizeof v)) n->meta = n->left = (int)strnum(v) > 0 ? (int)strnum(v) : 0;
    http_header(&n->h, "icy-name", n->name, sizeof n->name);
    http_header(&n->h, "content-type", n->type, sizeof n->type);
    pthread_mutex_init(&n->mu, 0);
    pthread_cond_init(&n->cv, 0);
    if (pthread_create(&n->th, 0, reader, n)) { http_close(&n->h); free(n); snprintf(why, cap, "no memory"); return 0; }
    return n;
}
int net_read(net_t *n, void *buf, int size)
{
    pthread_mutex_lock(&n->mu);
    while (n->in == n->out && !n->over && !n->cancel) pthread_cond_wait(&n->cv, &n->mu);
    int k = n->cancel ? -1 : (int)(n->in - n->out < (size_t)size ? n->in - n->out : (size_t)size);
    for (int i = 0; i < k; i++) ((uint8_t *)buf)[i] = n->ring[n->out++ % CAP];
    pthread_cond_broadcast(&n->cv);
    pthread_mutex_unlock(&n->mu);
    return k;
}
int net_ready(net_t *n) { pthread_mutex_lock(&n->mu); int k = (int)(n->in - n->out); pthread_mutex_unlock(&n->mu); return k; }
int net_over(net_t *n) { pthread_mutex_lock(&n->mu); int k = n->over; pthread_mutex_unlock(&n->mu); return k; }
int net_title(net_t *n, char *t, size_t cap)
{
    pthread_mutex_lock(&n->mu);
    int f = n->fresh;
    if (f) snprintf(t, cap, "%s", n->title);
    n->fresh = 0;
    pthread_mutex_unlock(&n->mu);
    return f;
}
const char *net_name(net_t *n) { return n->name; }
const char *net_type(net_t *n) { return n->type; }
void net_cancel(net_t *n)
{
    pthread_mutex_lock(&n->mu);
    n->cancel = 1;
    pthread_cond_broadcast(&n->cv);
    pthread_mutex_unlock(&n->mu);
}
void net_close_stream(net_t *n)
{
    net_cancel(n);
    if (n->h.sock > 0) shutdown((int)n->h.sock, SHUT_RDWR);   /* (its reader, waiting for the network, wakes) */
    pthread_join(n->th, 0);
    http_close(&n->h);
    free(n);
}
