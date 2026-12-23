/*
 * vpn - A VPN client: WireGuard (wg.c) and OpenVPN (ovpn.c), for the whole
 * computer. It holds netd's tunnel (NET_TUN): what goes to the networks
 * the server gives (or everything) is handed to it, encrypted and sent to
 * the server; what comes back is decrypted and received as from a network.
 *
 *   vpn [status]              the connection: its state, address, traffic
 *   vpn list                  the connections kept, in /etc/vpn
 *   vpn up NAME               connects (in the background; root)
 *   vpn down                  disconnects
 *   vpn run NAME              connects in the foreground, saying what it does
 *   vpn import FILE [NAME]    keeps a WireGuard .conf or an OpenVPN .ovpn file
 *   vpn remove NAME
 *   vpn login NAME USER       the user and password an OpenVPN server asks for
 *   vpn genkey                a WireGuard key pair: private, then public
 *
 * /etc/vpn (root's only) holds NAME.conf (WireGuard), NAME.ovpn (OpenVPN,
 * the certificates and keys it names put in it at import) and NAME.auth.
 * Settings > VPN runs this program. See docs/vpn.md.
 *
 * Part of SIEOS. (c) Olivier Moulin. SPDX-License-Identifier: GPL-3.0-only
 */
#include "vpn.h"

int fg;
net_tun_t tun;
static long netport;

/* ---- Small things both protocols use (and the library has not). */
int strncmp(const char *a, const char *b, size_t n)
{
    for (size_t i = 0; i < n; i++) { if (a[i] != b[i]) return (unsigned char)a[i] - (unsigned char)b[i]; if (!a[i]) break; }
    return 0;
}
void *memchr(const void *s, int c, size_t n)
{
    const unsigned char *p = s;
    for (size_t i = 0; i < n; i++) if (p[i] == (unsigned char)c) return (void *)(p + i);
    return 0;
}
char *strrchr(const char *s, int c)
{
    const char *r = 0;
    for (;; s++) { if (*s == (char)c) r = s; if (!*s) return (char *)r; }
}
char *strstr(const char *h, const char *n)
{
    size_t k = strlen(n);
    for (; *h; h++) if (!strncmp(h, n, k)) return (char *)h;
    return k ? 0 : (char *)h;
}
char *strdup(const char *s)
{
    size_t n = strlen(s) + 1;
    char *d = malloc(n);
    if (d) memcpy(d, s, n);
    return d;
}
uint32_t le32(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }
void ple32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24); }
uint32_t be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3]; }
void pbe32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v; }
int64_t ms_now(void) { return sys_clock() / 1000000; }
uint32_t mask_of(int bits) { return bits <= 0 ? 0 : bits >= 32 ? 0xffffffff : ~0u << (32 - bits); }

typedef struct { char *s; size_t n, cap; } sbuf_t;
static void sput(void *ctx, char c) { sbuf_t *b = ctx; if (b->n + 1 < b->cap) { b->s[b->n++] = c; b->s[b->n] = 0; } }
static void fmt(char *s, size_t cap, const char *f, ...)
{
    sbuf_t b = { s, 0, cap };
    s[0] = 0;
    va_list ap;
    va_start(ap, f);
    vformat(sput, &b, f, ap);
    va_end(ap);
}

void say(const char *f, ...)
{
    if (!fg) return;
    char s[300];
    sbuf_t b = { s, 0, sizeof s };
    s[0] = 0;
    va_list ap;
    va_start(ap, f);
    vformat(sput, &b, f, ap);
    va_end(ap);
    printf("vpn: %s\n", s);
}

void state(const char *f, ...)
{
    sbuf_t b = { tun.state, 0, sizeof tun.state };
    tun.state[0] = 0;
    va_list ap;
    va_start(ap, f);
    vformat(sput, &b, f, ap);
    va_end(ap);
    tun_set();
    say("%s", tun.state);
}

static long netd(msg_t *m)
{
    long e = call_named(&netport, "net", m, 0);
    return e < 0 ? e : (long)m->w[0];
}

/* The tunnel is ours from the first SET until someone ends it (vpn down:
 * -ESHUTDOWN, and we end too). A netd that started again has lost it, and
 * our socket: -ECONNRESET, so we connect again and take it anew. */
static long heldport;
static long lost(long e) { return e == -ESHUTDOWN && netport != heldport ? -ECONNRESET : e; }
long tun_set(void)
{
    msg_t m = { .w = { NET_TUN, NET_TUN_SET, netport <= 0 || netport != heldport }, .sbuf = &tun, .slen = sizeof tun };
    long r = netd(&m);
    if (!r) heldport = netport;
    return r;
}

/* What goes to netd with the next WAIT (or a WRITE when full): packets out
 * of the tunnel, datagrams to the server (proto.h's NET_TUN). */
static uint8_t wbuf[NET_MAX];
static size_t wlen;
static long wsock;
void tun_flush(void)
{
    if (!wlen) return;
    msg_t m = { .w = { NET_TUN, NET_TUN_WRITE, (uint64_t)wsock }, .sbuf = wbuf, .slen = wlen };
    netd(&m);
    wlen = 0;
}
void tun_sendto(long sock, uint32_t ip, uint16_t port, const void *d, size_t n)
{
    if (n > 1472) return;
    if ((wlen && wsock != sock) || wlen + 8 + n > sizeof wbuf) tun_flush();
    wsock = sock;
    wbuf[wlen] = (uint8_t)(n + 6); wbuf[wlen + 1] = (uint8_t)((n + 6) >> 8 | 0x80);
    pbe32(wbuf + wlen + 2, ip); wbuf[wlen + 6] = (uint8_t)(port >> 8); wbuf[wlen + 7] = (uint8_t)port;
    memcpy(wbuf + wlen + 8, d, n);
    wlen += 8 + n;
}
void tun_put(const uint8_t *p, size_t n)
{
    if (n < 20 || n > 1500) return;
    size_t tl = (size_t)p[2] << 8 | p[3];      /* (padding after the packet: not given) */
    if ((p[0] >> 4) != 4 || tl < 20 || tl > n) return;
    if (!allowed_src(be32(p + 12))) return;    /* only what the server may send from */
    if (wlen + 2 + tl > sizeof wbuf) tun_flush();
    wbuf[wlen] = (uint8_t)tl; wbuf[wlen + 1] = (uint8_t)(tl >> 8);
    memcpy(wbuf + wlen + 2, p, tl);
    wlen += 2 + tl;
}

long tun_wait(long sock, unsigned ms, const tun_cb_t *cb, int *ready)
{
    static uint8_t in[NET_MAX];
    if (wlen && wsock != sock) tun_flush();
    msg_t m = { .w = { NET_TUN, NET_TUN_WAIT, (uint64_t)sock, ms ? ms : 1 }, .sbuf = wbuf, .slen = wlen, .rbuf = in, .rlen = sizeof in };
    long r = netd(&m);
    wlen = 0;
    if (r < 0) return lost(r);
    *ready = (int)m.w[1];
    size_t n = m.rlen;
    for (size_t off = 0; off + 2 <= n;) {
        size_t l = (in[off] | in[off + 1] << 8) & 0x7fff;
        const uint8_t *p = in + off + 2;
        if (off + 2 + l > n) break;
        if (in[off + 1] & 0x80) { if (l >= 6 && cb && cb->dgram) cb->dgram(be32(p), (uint16_t)(p[4] << 8 | p[5]), p + 6, l - 6); }
        else if (cb && cb->into) cb->into(p, l);
        off += 2 + l;
    }
    return (long)n;
}

int allowed_src(uint32_t src)
{
    if (tun.ip && (src & tun.mask) == (tun.ip & tun.mask)) return 1;
    for (int i = 0; i < tun.nroutes && i < 16; i++) if ((src & tun.route[i][1]) == tun.route[i][0]) return 1;
    return 0;
}

int vip(const char *s, uint32_t *ip, int *bits)
{
    uint32_t v = 0;
    for (int i = 0; i < 4; i++) {
        if (*s < '0' || *s > '9') return -1;
        unsigned o = 0;
        while (*s >= '0' && *s <= '9') o = o * 10 + (unsigned)(*s++ - '0');
        if (o > 255 || (i < 3 && *s++ != '.')) return -1;
        v = v << 8 | o;
    }
    int b = 32;
    if (*s == '/') {
        s++; b = 0;
        if (*s < '0' || *s > '9') return -1;
        while (*s >= '0' && *s <= '9') b = b * 10 + (*s++ - '0');
        if (b > 32) return -1;
    }
    if (*s && *s != ' ' && *s != '\t' && *s != ',' && *s != '\r' && *s != '\n') return -1;
    *ip = v;
    if (bits) *bits = b;
    else if (b != 32) return -1;
    return 0;
}

long resolve(conf_t *c, int i, uint32_t *ip)
{
    if (!vip(c->host[i], ip, 0)) return 0;
    return net_resolve(c->host[i], ip, 10000);
}

static const char B64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
int b64(uint8_t *out, size_t cap, const char *in, size_t n)
{
    uint32_t acc = 0;
    int bits = 0;
    size_t o = 0;
    for (size_t i = 0; i < n; i++) {
        char ch = in[i];
        if (ch == '=' ) break;
        if (ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n') continue;
        const char *q = strchr(B64, ch);
        if (!q || !ch) return -1;
        acc = acc << 6 | (uint32_t)(q - B64);
        if ((bits += 6) >= 8) {
            bits -= 8;
            if (o >= cap) return -1;
            out[o++] = (uint8_t)(acc >> bits);
        }
    }
    return (int)o;
}
static void b64_out(char *s, const uint8_t *p, size_t n)
{
    size_t o = 0;
    for (size_t i = 0; i < n; i += 3) {
        uint32_t v = (uint32_t)p[i] << 16 | (i + 1 < n ? p[i + 1] << 8 : 0) | (i + 2 < n ? p[i + 2] : 0);
        s[o++] = B64[v >> 18]; s[o++] = B64[v >> 12 & 63];
        s[o++] = i + 1 < n ? B64[v >> 6 & 63] : '='; s[o++] = i + 2 < n ? B64[v & 63] : '=';
    }
    s[o] = 0;
}

/* ---- The connections in /etc/vpn. */
static int name_ok(const char *n)
{
    if (!*n || strlen(n) > 31 || *n == '.') return 0;
    for (; *n; n++)
        if (!((*n >= 'a' && *n <= 'z') || (*n >= 'A' && *n <= 'Z') || (*n >= '0' && *n <= '9') || *n == '-' || *n == '_' || *n == '.')) return 0;
    return 1;
}

static int load(const char *name, conf_t *c, const char **why)
{
    char p[96];
    memset(c, 0, sizeof *c);
    if (!name_ok(name)) { *why = "no such connection"; return -1; }
    strlcpy(c->name, name, sizeof c->name);
    fmt(p, sizeof p, "%s/%s.conf", VPN_DIR, name);
    char *t = file_get(p, 0);
    c->kind = NET_TUN_WG;
    if (!t) {
        fmt(p, sizeof p, "%s/%s.ovpn", VPN_DIR, name);
        t = file_get(p, 0);
        c->kind = NET_TUN_OVPN;
    }
    if (!t) { *why = "no such connection"; return -1; }
    int r = c->kind == NET_TUN_WG ? wg_parse(c, t, why) : ovpn_parse(c, t, why);
    free(t);
    if (r) return r;
    if (c->kind == NET_TUN_OVPN && c->auth_user && !c->user[0]) {
        fmt(p, sizeof p, "%s/%s.auth", VPN_DIR, name);
        char *a = file_get(p, 0), *nl;
        if (!a || !(nl = strchr(a, '\n'))) { free(a); *why = "a user and password are needed (vpn login)"; return -1; }
        *nl = 0;
        char *pw = nl + 1, *e = strchr(pw, '\n');
        if (e) *e = 0;
        if (nl > a && nl[-1] == '\r') nl[-1] = 0;
        if (e && e > pw && e[-1] == '\r') e[-1] = 0;
        strlcpy(c->user, a, sizeof c->user); strlcpy(c->pass, pw, sizeof c->pass);
        wipe(a, strlen(a)); free(a);
    }
    return 0;
}

static long put_file(const char *path, const void *data, size_t n)
{
    char tmp[112];
    fmt(tmp, sizeof tmp, "%s.new", path);
    long h = fs_open(tmp, FS_WRONLY | FS_CREAT | FS_TRUNC, 0600);
    if (h < 0) return h;
    long r = fs_write(h, 0, data, n);
    fs_close(h);
    if (r == (long)n) r = fs_rename(tmp, path);
    else { fs_unlink(tmp); if (r >= 0) r = -EIO; }
    return r;
}

static long info(net_tun_t *t)
{
    msg_t m = { .w = { NET_TUN, NET_TUN_INFO }, .rbuf = t, .rlen = sizeof *t };
    long r = netd(&m);
    if (r < 0) memset(t, 0, sizeof *t);
    return r;
}

static void bytes(char *s, uint64_t n)
{
    if (n < 10000) fmt(s, 16, "%lu B", (unsigned long)n);
    else if (n < 10000000) fmt(s, 16, "%lu KB", (unsigned long)(n / 1000));
    else fmt(s, 16, "%lu MB", (unsigned long)(n / 1000000));
}

static int status(void)
{
    net_tun_t t;
    char a[16], b[16], c[16], d[24];
    if (info(&t) < 0 || !t.pid) { printf("vpn: not connected\n"); return 0; }
    printf("%s (%s): %s\n", t.name, t.kind == NET_TUN_WG ? "WireGuard" : "OpenVPN", t.state);
    if (t.ip) {
        printf("  address %s/%d", net_ntoa(t.ip, a), 32 - __builtin_ctz(t.mask ? t.mask : 1));
        if (t.dns[0]) printf(", DNS %s", net_ntoa(t.dns[0], b));
        int all = 0;
        for (int i = 0; i < t.nroutes; i++) all |= !t.route[i][1];
        printf(all ? ", all traffic\n" : ", routes:");
        for (int i = 0; !all && i < t.nroutes && i < 16; i++)
            printf(" %s/%d", net_ntoa(t.route[i][0], c), 32 - __builtin_ctz(t.route[i][1] ? t.route[i][1] : 1));
        if (!all) printf("\n");
        date_str(t.since * 1000000000LL, d);
        bytes(a, t.rx_bytes); bytes(b, t.tx_bytes);
        printf("  since %s, in %s, out %s\n", d, a, b);
    }
    return 0;
}

static int list(void)
{
    long h = fs_open(VPN_DIR, FS_RDONLY | FS_DIRECTORY, 0);
    if (h < 0) { printf("vpn: no connections (vpn import FILE)\n"); return 0; }
    net_tun_t t;
    info(&t);
    static char buf[4096];
    uint64_t cur = 0, ino;
    long n;
    int type, any = 0;
    char name[256];
    while ((n = fs_readdir(h, &cur, buf, sizeof buf)) > 0)
        for (const char *p = buf; fs_dirent(&p, buf + n, &ino, &type, name);) {
            size_t l = strlen(name);
            int wg = l > 5 && !strcmp(name + l - 5, ".conf"), ov = l > 5 && !strcmp(name + l - 5, ".ovpn");
            if (!wg && !ov) continue;
            name[l - 5] = 0;
            printf("%s\t%s%s\n", name, wg ? "WireGuard" : "OpenVPN", t.pid && !strcmp(t.name, name) ? "\tconnected" : "");
            any = 1;
        }
    fs_close(h);
    if (!any) printf("vpn: no connections (vpn import FILE)\n");
    return 0;
}

/* ---- Connecting: in the background (up), or here (run). */
static int rest(int64_t ms)              /* wait so long; 1: the tunnel was ended (vpn down) */
{
    int rd;
    for (int64_t t, until = ms_now() + ms; (t = ms_now()) < until;) {
        long r = tun_wait(0, (unsigned)(until - t > 60000 ? 60000 : until - t), 0, &rd);
        if (r == -ESHUTDOWN) return 1;
        if (r < 0) { sys_sleep(1000000000); tun_set(); }      /* (netd started again) */
    }
    return 0;
}
#define SHOWN 3600000                    /* an error that trying again does not mend: shown for an hour */
static int connect_run(const char *name)
{
    conf_t c;
    const char *why;
    memset(&tun, 0, sizeof tun);
    strlcpy(tun.name, name, sizeof tun.name);
    int bad = load(name, &c, &why);
    if (!bad) { tun.kind = c.kind; tun.mtu = c.mtu; }
    strlcpy(tun.state, "connecting", sizeof tun.state);
    long h = tun_set();
    if (h < 0) { printf("vpn: %s\n", h == -EPERM ? "only root may connect (or Settings > VPN)" : h == -EBUSY ? "another connection is up: vpn down first" : net_strerror(h)); return 1; }
    if (bad) { state("error: %s", why); if (!fg) rest(SHOWN); goto out; }
    say("connecting");
    int wait_s = 2;
    for (;;) {
        long r = c.kind == NET_TUN_WG ? wg_run(&c) : ovpn_run(&c);
        if (r == -ESHUTDOWN) break;
        if (r == VPN_FATAL) { if (!fg) rest(SHOWN); break; }
        tun.ip = 0;
        if (strncmp(tun.state, "error", 5)) state("error: %s", net_strerror(r));
        say("again in %d s", wait_s);
        if (rest(wait_s * 1000L)) break;
        wait_s = wait_s * 2 > 60 ? 60 : wait_s * 2;
    }
out:;
    msg_t m = { .w = { NET_TUN, NET_TUN_DOWN, 1 } };              /* (if it is still ours) */
    netd(&m);
    wipe(&c, sizeof c);
    say("disconnected");
    return 0;
}

static int up(const char *name)
{
    conf_t c;
    const char *why;
    net_tun_t t;
    if (load(name, &c, &why)) { printf("vpn: %s: %s\n", name, why); return 1; }
    wipe(&c, sizeof c);
    if (info(&t) >= 0 && t.pid && !strncmp(t.state, "error", 5) && !strcmp(t.name, name)) {   /* (it failed: anew) */
        msg_t m = { .w = { NET_TUN, NET_TUN_DOWN } };
        netd(&m);
        t.pid = 0;
    }
    if (t.pid) {
        if (!strcmp(t.name, name)) { printf("vpn: %s: already connected\n", name); return 0; }
        printf("vpn: %s is connected: vpn down first\n", t.name);
        return 1;
    }
    char args[64];
    fmt(args, sizeof args, "vpn run -b %s", name);
    mk_spawn_t o = { .flags = SPAWN_PGROUP };
    long pid = spawn_file("/bin/vpn", args, 0, 0, &o);
    if (pid < 0) { printf("vpn: %s\n", net_strerror(pid)); return 1; }
    for (int i = 0; i < 300; i++) {                  /* 30 s for news */
        sys_sleep(100000000);
        if (info(&t) < 0 || t.pid != pid) continue;
        if (!strncmp(t.state, "connected", 9)) {
            char a[16];
            printf("vpn: %s connected, address %s\n", name, net_ntoa(t.ip, a));
            return 0;
        }
        if (!strncmp(t.state, "error", 5)) {
            printf("vpn: %s: %s (it tries again; vpn down stops it)\n", name, t.state);
            return 1;
        }
    }
    printf("vpn: %s: %s (it goes on; vpn down stops it)\n", name, t.pid == pid ? t.state : "no news");
    return 1;
}

static int down(void)
{
    net_tun_t t;
    if (info(&t) < 0 || !t.pid) { printf("vpn: not connected\n"); return 0; }
    msg_t m = { .w = { NET_TUN, NET_TUN_DOWN } };
    long r = netd(&m);
    if (r < 0) { printf("vpn: %s\n", r == -EPERM ? "only root may disconnect (or Settings > VPN)" : net_strerror(r)); return 1; }
    printf("vpn: %s disconnected\n", t.name);
    return 0;
}

/* ---- Keeping connections. */
int ovpn_import(char **text, const char *dir, const char **why);
static int import(const char *file, const char *name)
{
    char *t = file_get(file, 0), nm[32], p[96];
    if (!t) { printf("vpn: %s: cannot read it\n", file); return 1; }
    int wg = strstr(t, "[Interface]") != 0;
    if (!name) {                                     /* its file's name, without .conf/.ovpn */
        const char *b = strrchr(file, '/');
        strlcpy(nm, b ? b + 1 : file, sizeof nm);
        char *dot = strrchr(nm, '.');
        if (dot && dot != nm) *dot = 0;
        name = nm;
    }
    if (!name_ok(name)) { printf("vpn: %s: a name of letters, digits, - _ and . please\n", name); free(t); return 1; }
    conf_t c;
    const char *why = 0;
    if (!wg) {                                       /* the files it names, put in it */
        char dir[FS_PATH];
        strlcpy(dir, file, sizeof dir);
        char *sl = strrchr(dir, '/');
        if (sl) *sl = 0; else strlcpy(dir, ".", sizeof dir);
        if (ovpn_import(&t, dir, &why)) { printf("vpn: %s: %s\n", file, why); free(t); return 1; }
    }
    memset(&c, 0, sizeof c);
    char *copy = strdup(t);
    int r = wg ? wg_parse(&c, copy, &why) : ovpn_parse(&c, copy, &why);
    free(copy);
    if (r) { printf("vpn: %s: %s\n", file, why); free(t); return 1; }
    fs_mkdir(VPN_DIR, 0700);
    fmt(p, sizeof p, "%s/%s.%s", VPN_DIR, name, wg ? "conf" : "ovpn");
    long e = put_file(p, t, strlen(t));
    wipe(t, strlen(t)); free(t);
    if (e < 0) { printf("vpn: %s: %s\n", p, e == -EACCES || e == -EPERM ? "only root may keep connections" : net_strerror(e)); return 1; }
    fmt(p, sizeof p, "%s/%s.%s", VPN_DIR, name, wg ? "ovpn" : "conf");   /* (one kind per name) */
    fs_unlink(p);
    printf("vpn: %s kept (%s)%s\n", name, wg ? "WireGuard" : "OpenVPN",
           !wg && c.auth_user && !c.user[0] ? "; it needs a user and password: vpn login NAME USER" : "");
    return 0;
}

static int login(const char *name, const char *user, const char *pass)
{
    char p[96], a[128], s[300];
    if (!name_ok(name)) { printf("vpn: no such connection\n"); return 1; }
    if (!pass) {
        printf("password for %s: ", user);
        con_echo(0);
        long n = con_read(a, sizeof a - 1);
        con_echo(1);
        printf("\n");
        if (n <= 0) return 1;
        a[n] = 0;
        while (n && (a[n - 1] == '\n' || a[n - 1] == '\r')) a[--n] = 0;
        pass = a;
    }
    fmt(s, sizeof s, "%s\n%s\n", user, pass);
    fmt(p, sizeof p, "%s/%s.auth", VPN_DIR, name);
    long e = put_file(p, s, strlen(s));
    wipe(s, sizeof s); wipe(a, sizeof a);
    if (e < 0) { printf("vpn: %s\n", e == -EACCES || e == -EPERM ? "only root may do that" : net_strerror(e)); return 1; }
    return 0;
}

static int genkey(void)
{
    uint8_t k[32], pub[32];
    char s[48];
    sys_random(k, 32);
    k[0] &= 248; k[31] = (k[31] & 127) | 64;
    x25519_base(pub, k);
    b64_out(s, k, 32); printf("%s\n", s);
    b64_out(s, pub, 32); printf("%s\n", s);
    wipe(k, 32); wipe(s, sizeof s);
    return 0;
}

static int usage(void)
{
    printf("usage: vpn [status] | list | up NAME | down | run NAME | import FILE [NAME] | remove NAME\n"
           "           | login NAME USER [PASSWORD] | genkey\n");
    return 2;
}

int main(int argc, char **argv)
{
    if (argc < 2 || !strcmp(argv[1], "status")) return status();
    const char *cmd = argv[1];
    if (!strcmp(cmd, "list")) return list();
    if (!strcmp(cmd, "down")) return down();
    if (!strcmp(cmd, "genkey")) return genkey();
    if (!strcmp(cmd, "up") && argc == 3) return up(argv[2]);
    if (!strcmp(cmd, "run") && argc >= 3) {
        int b = !strcmp(argv[2], "-b");
        if (b + 3 != argc) return usage();
        fg = !b;
        return connect_run(argv[2 + b]);
    }
    if (!strcmp(cmd, "import") && (argc == 3 || argc == 4)) return import(argv[2], argc == 4 ? argv[3] : 0);
    if (!strcmp(cmd, "login") && (argc == 4 || argc == 5)) return login(argv[2], argv[3], argc == 5 ? argv[4] : 0);
    if (!strcmp(cmd, "remove") && argc == 3) {
        char p[96];
        int any = 0;
        static const char *ext[] = { "conf", "ovpn", "auth" };
        if (!name_ok(argv[2])) { printf("vpn: no such connection\n"); return 1; }
        for (int i = 0; i < 3; i++) { fmt(p, sizeof p, "%s/%s.%s", VPN_DIR, argv[2], ext[i]); any |= fs_unlink(p) == 0; }
        if (!any) printf("vpn: %s: no such connection (or only root may remove it)\n", argv[2]);
        else printf("vpn: %s removed\n", argv[2]);
        return !any;
    }
    return usage();
}
