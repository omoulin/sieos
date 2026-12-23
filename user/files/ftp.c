/*
 * ftp.c - FTP servers (RFC 959, docs/files.md): a login (anonymous when no
 * user is given), binary transfers, passive mode only (EPSV, else PASV), the
 * list from MLSD (RFC 3659) when the server has it, else LIST in the
 * Unix "ls -l" form. Plain FTP: the password and the files go in clear
 * (no FTPS), which the window says.
 *
 *   files ──USER / PASS / CWD / MLSD / RETR / STOR / DELE / MKD / RNFR+RNTO──► server :21
 *         ◄── one data connection a transfer (the port the server gives) ──┘
 *
 * One control connection per server and user, kept between commands; one
 * that the server closed is made again once.
 *
 * Part of SIEOS. (c) Olivier Moulin. SPDX-License-Identifier: GPL-3.0-only
 */
#include "files.h"

#define TMO 30000

typedef struct {
    int used, mlsd;
    char host[128], user[64];
    uint16_t port;
    uint32_t ip;
    long sock;
    char in[1024]; size_t inl;          /* what came from the server, not read yet */
} conn_t;
static conn_t cn[4];
static char reply[512];                  /* the last reply's last line */

static void drop(conn_t *c) { if (c->sock > 0) net_close(c->sock); memset(c, 0, sizeof *c); }

static long line(conn_t *c, char *out, size_t cap)    /* one line of the control connection, no \r\n */
{
    for (;;) {
        char *nl = memchr(c->in, '\n', c->inl);
        if (nl) {
            size_t n = (size_t)(nl - c->in) + 1, k = n - 1;
            if (k && c->in[k - 1] == '\r') k--;
            if (k >= cap) k = cap - 1;
            memcpy(out, c->in, k); out[k] = 0;
            memmove(c->in, c->in + n, c->inl - n); c->inl -= n;
            return 0;
        }
        if (c->inl == sizeof c->in) c->inl = 0;           /* (an endless line: dropped) */
        long r = net_recv(c->sock, c->in + c->inl, sizeof c->in - c->inl, TMO);
        if (r <= 0) return r ? r : -EPIPE;
        c->inl += (size_t)r;
    }
}
static long answer(conn_t *c)            /* -> the reply code (multi-line replies read through) */
{
    char l[512];
    long e = line(c, l, sizeof l);
    if (e < 0) return e;
    if (strlen(l) < 3) return -EPROTO;
    if (l[3] == '-') {
        char code[4]; memcpy(code, l, 3); code[3] = 0;
        do if ((e = line(c, l, sizeof l)) < 0) return e;
        while (strncmp(l, code, 3) || l[3] != ' ');
    }
    strlcpy(reply, l, sizeof reply);
    return (l[0] - '0') * 100 + (l[1] - '0') * 10 + (l[2] - '0');
}
static long cmd(conn_t *c, const char *verb, const char *arg)   /* -> the reply code */
{
    char m[1100];
    size_t n = strlcpy(m, verb, sizeof m);
    if (arg) { m[n++] = ' '; n += strlcpy(m + n, arg, sizeof m - n); }
    if (n + 2 >= sizeof m || strchr(m, '\n') || strchr(m, '\r')) return -EINVAL;
    m[n++] = '\r'; m[n++] = '\n';
    long e = net_send(c->sock, m, n);
    if (e < 0) return e;
    return answer(c);
}
static long no(long code)
{
    const char *t = reply[0] ? reply + 4 : "";
    say_why("the server says: %s", t);
    return code == 530 ? -EPERM : code == 550 ? -ENOENT : code == 553 ? -EACCES : code == 552 ? -ENOSPC :
           code == 421 ? -EPIPE : -EIO;
}

static conn_t *connect_to(const loc_t *l, long *err)
{
    uint16_t port = l->port ? l->port : 21;
    for (int i = 0; i < 4; i++)
        if (cn[i].used && cn[i].port == port && !strcmp(cn[i].host, l->host) && !strcmp(cn[i].user, l->user)) return &cn[i];
    conn_t *c = 0;
    for (int i = 0; i < 4 && !c; i++) if (!cn[i].used) c = &cn[i];
    if (!c) { c = &cn[0]; drop(c); }
    uint32_t ip;
    long e = net_resolve(l->host, &ip, 0);
    if (e < 0) { say_why("no such server: %s", l->host); *err = e; return 0; }
    if ((e = net_connect(ip, port, 0)) < 0) { say_why("%s does not answer on port %d", l->host, port); *err = e; return 0; }
    memset(c, 0, sizeof *c);
    c->used = 1; c->sock = e; c->port = port; c->ip = ip;
    strlcpy(c->host, l->host, sizeof c->host); strlcpy(c->user, l->user, sizeof c->user);
    if ((e = answer(c)) != 220) goto bad;
    e = cmd(c, "USER", l->user[0] ? l->user : "anonymous");
    if (e == 331) e = cmd(c, "PASS", l->user[0] ? l->pass : "guest@");
    if (e != 230 && e != 202) goto bad;
    if ((e = cmd(c, "TYPE", "I")) != 200) goto bad;
    c->mlsd = 1;
    return c;
bad:
    *err = e < 0 ? e : no(e);
    if (e < 0 && !why[0]) say_why("the connection to %s was lost", l->host);
    drop(c);
    return 0;
}

/* A data connection: EPSV (|||port|), else PASV (h1,h2,h3,h4,p1,p2), to the control's own address. */
static long data(conn_t *c)
{
    long e = cmd(c, "EPSV", 0);
    long port = -1;
    if (e == 229) {
        char *p = strstr(reply, "|||");
        if (p) { port = 0; for (p += 3; *p >= '0' && *p <= '9'; p++) port = port * 10 + *p - '0'; }
    } else if (e >= 0) {
        if ((e = cmd(c, "PASV", 0)) != 227) return e < 0 ? e : no(e);
        char *p = strchr(reply, '(');
        long v[6] = { 0 }; int k = 0;
        for (p = p ? p + 1 : reply + 4; *p && k < 6; p++) {
            if (*p >= '0' && *p <= '9') v[k] = v[k] * 10 + *p - '0';
            else if (*p == ',') k++;
            else if (*p == ')') { k++; break; }
        }
        if (k == 6) port = v[4] * 256 + v[5];
    } else return e;
    if (port <= 0 || port > 65535) { say_why("the server gave no passive port"); return -EPROTO; }
    return net_connect(c->ip, (uint16_t)port, 0);
}

static int same_conn(conn_t *c) { return c->used; }

#define WITH(l, body_) \
    for (int try_ = 0; try_ < 2; try_++) { \
        long e_ = 0; conn_t *c = connect_to(l, &e_); \
        if (!c) return e_; \
        long r_ = (body_); \
        if (r_ == -EPIPE && !try_) { if (same_conn(c)) drop(c); continue; } \
        return r_; \
    } \
    return -EPIPE;

static long code_or(conn_t *c, long e)    /* a reply code -> 0 (2xx), or the error */
{
    if (e < 0) { drop(c); return e == -ETIMEDOUT ? e : -EPIPE; }
    if (e == 421) { drop(c); return -EPIPE; }
    return e >= 200 && e < 300 ? 0 : no(e);
}

/* "type=dir;size=12;modify=20240101120000; name" */
static int64_t days(int y, int m, int d)       /* days since 1970-01-01 */
{
    y -= m <= 2;
    int64_t era = (y >= 0 ? y : y - 399) / 400, yoe = y - era * 400;
    int64_t doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1, doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + doe - 719468;
}
static long num(const char *s, int n) { long v = 0; for (int i = 0; i < n; i++) { if (s[i] < '0' || s[i] > '9') return -1; v = v * 10 + s[i] - '0'; } return v; }
static int mlsd_line(char *l, fent_t *e)
{
    char *sp = strchr(l, ' ');
    if (!sp) return 0;
    *sp = 0;
    memset(e, 0, sizeof *e);
    strlcpy(e->name, sp + 1, sizeof e->name);
    int type = 0;
    for (char *f = l; *f; ) {
        char *end = strchr(f, ';'), *eq = strchr(f, '=');
        if (end) *end = 0;
        if (eq) {
            *eq = 0;
            char *v = eq + 1;
            for (char *p = f; *p; p++) if (*p >= 'A' && *p <= 'Z') *p += 32;
            for (char *p = v; *p; p++) if (*p >= 'A' && *p <= 'Z') *p += 32;
            if (!strcmp(f, "type")) type = !strcmp(v, "dir") ? 1 : !strcmp(v, "file") ? 2 : 3;
            else if (!strcmp(f, "size")) { e->size = 0; for (; *v >= '0' && *v <= '9'; v++) e->size = e->size * 10 + (uint64_t)(*v - '0'); }
            else if (!strcmp(f, "modify") && strlen(v) >= 14) {
                long y = num(v, 4), mo = num(v + 4, 2), d = num(v + 6, 2), h = num(v + 8, 2), mi = num(v + 10, 2), s = num(v + 12, 2);
                if (y > 0 && mo > 0 && d > 0 && h >= 0 && mi >= 0 && s >= 0) e->mtime = days((int)y, (int)mo, (int)d) * 86400 + h * 3600 + mi * 60 + s;
            }
        }
        if (!end) break;
        f = end + 1;
    }
    e->dir = type == 1;
    if (e->dir) e->size = 0;
    return (type == 1 || type == 2) && e->name[0];
}
/* "drwxr-xr-x 2 user group 4096 Jan  1 12:00 name" */
static int list_line(char *l, fent_t *e)
{
    char *w[9]; int k = 0;
    char *p = l;
    while (k < 8) {
        while (*p == ' ') p++;
        if (!*p) return 0;
        w[k++] = p;
        while (*p && *p != ' ') p++;
        if (*p) *p++ = 0;
    }
    while (*p == ' ') p++;
    if (!*p || (l[0] != 'd' && l[0] != '-' && l[0] != 'l')) return 0;
    memset(e, 0, sizeof *e);
    if (l[0] == 'l') { char *a = strstr(p, " -> "); if (a) *a = 0; }
    strlcpy(e->name, p, sizeof e->name);
    e->dir = l[0] == 'd';
    for (char *s = w[4]; !e->dir && *s >= '0' && *s <= '9'; s++) e->size = e->size * 10 + (uint64_t)(*s - '0');
    static const char mon[] = "janfebmaraprmayjunjulaugsepoctnovdec";
    int m = 0;
    for (int i = 0; i < 12; i++) if ((w[5][0] | 32) == mon[3 * i] && (w[5][1] | 32) == mon[3 * i + 1] && (w[5][2] | 32) == mon[3 * i + 2]) m = i + 1;
    long d = strnum(w[6]);
    if (m && d > 0) {
        long y, h = 0, mi = 0;
        if (strchr(w[7], ':')) {
            int64_t ns = sys_time(0), now = ns / 1000000000;
            y = 1970 + (long)(now / 31556952);                /* (this year, near enough; last year if in the future) */
            h = num(w[7], 2); mi = num(w[7] + 3, 2);
            if (days((int)y, m, (int)d) * 86400 > now + 86400) y--;
        } else y = strnum(w[7]);
        if (y > 0 && h >= 0 && mi >= 0) e->mtime = days((int)y, m, (int)d) * 86400 + h * 3600 + mi * 60;
    }
    return e->name[0] && strcmp(e->name, ".") && strcmp(e->name, "..");
}

static long do_list(conn_t *c, loc_t *l, each_fn f, void *ctx)
{
    long s = data(c);
    if (s < 0) return s == -EPIPE || s == -ETIMEDOUT ? code_or(c, s) : s;
    const char *path = l->path[0] ? l->path : "/";
    long e = c->mlsd ? cmd(c, "MLSD", path) : -1;
    int ml = c->mlsd;
    if (c->mlsd && (e == 500 || e == 502 || e == 504)) {      /* no MLSD: LIST (a new data connection) */
        net_close(s);
        c->mlsd = ml = 0;
        if ((s = data(c)) < 0) return s;
    }
    if (!ml) {
        if (cmd(c, "CWD", path) != 250) { net_close(s); return no(550); }
        e = cmd(c, "LIST", 0);
    }
    if (e != 150 && e != 125) { net_close(s); return code_or(c, e); }
    static char buf[2048];
    size_t n = 0;
    int stop = 0;
    for (;;) {
        long r = net_recv(s, buf + n, sizeof buf - 1 - n, TMO);
        if (r < 0) { net_close(s); drop(c); return r; }
        if (r == 0 && !n) break;
        n += (size_t)(r > 0 ? r : 0);
        buf[n] = 0;
        char *nl;
        while ((nl = memchr(buf, '\n', n)) || (r == 0 && n)) {
            size_t k = nl ? (size_t)(nl - buf) : n;
            char ln[1024];
            size_t m = k && buf[k - 1] == '\r' ? k - 1 : k;
            if (m >= sizeof ln) m = sizeof ln - 1;
            memcpy(ln, buf, m); ln[m] = 0;
            size_t used = nl ? k + 1 : n;
            memmove(buf, buf + used, n - used); n -= used;
            fent_t fe;
            if (!stop && (ml ? mlsd_line(ln, &fe) : list_line(ln, &fe)) && f(&fe, ctx)) stop = 1;
        }
        if (n == sizeof buf - 1) n = 0;
        if (r == 0) break;
    }
    net_close(s);
    return code_or(c, answer(c));
}
static long ftp_list(loc_t *l, each_fn f, void *ctx) { WITH(l, do_list(c, l, f, ctx)) }

static long do_stat(conn_t *c, loc_t *l, fent_t *e)
{
    memset(e, 0, sizeof *e);
    const char *bn = strrchr(l->path, '/');
    strlcpy(e->name, bn ? bn + 1 : l->path, sizeof e->name);
    if (!l->path[0] || !strcmp(l->path, "/")) { e->dir = 1; return 0; }
    long r = cmd(c, "SIZE", l->path);
    if (r == 213) {
        for (const char *p = reply + 4; *p >= '0' && *p <= '9'; p++) e->size = e->size * 10 + (uint64_t)(*p - '0');
        if (cmd(c, "MDTM", l->path) == 213 && strlen(reply) >= 18) {
            const char *v = reply + 4;
            long y = num(v, 4), mo = num(v + 4, 2), d = num(v + 6, 2), h = num(v + 8, 2), mi = num(v + 10, 2), s = num(v + 12, 2);
            if (y > 0 && mo > 0 && d > 0 && h >= 0 && mi >= 0 && s >= 0) e->mtime = days((int)y, (int)mo, (int)d) * 86400 + h * 3600 + mi * 60 + s;
        }
        return 0;
    }
    if (r < 0 || r == 421) return code_or(c, r);
    r = cmd(c, "CWD", l->path);                                /* a folder? */
    if (r == 250) { e->dir = 1; cmd(c, "CWD", "/"); return 0; }
    if (r < 0 || r == 421) return code_or(c, r);
    say_why("no such file or folder");
    return -ENOENT;
}
static long ftp_stat(loc_t *l, fent_t *e) { WITH(l, do_stat(c, l, e)) }
static long ftp_mkdir(loc_t *l) { WITH(l, code_or(c, cmd(c, "MKD", l->path))) }
static long ftp_remove(loc_t *l, int dir) { WITH(l, code_or(c, cmd(c, dir ? "RMD" : "DELE", l->path))) }
static long do_rename(conn_t *c, loc_t *a, loc_t *b)
{
    long e = cmd(c, "RNFR", a->path);
    if (e != 350) return code_or(c, e);
    return code_or(c, cmd(c, "RNTO", b->path));
}
static long ftp_rename(loc_t *a, loc_t *b)
{
    if (strcmp(a->host, b->host) || a->port != b->port) return -EXDEV;
    WITH(a, do_rename(c, a, b))
}

typedef struct { conn_t *c; long s; } fh_t;
static fh_t fhs[4];
static long do_open(conn_t *c, loc_t *l, int write, void **h)
{
    fh_t *f = 0;
    for (int i = 0; i < 4 && !f; i++) if (!fhs[i].c) f = &fhs[i];
    if (!f) return -EMFILE;
    for (int i = 0; i < 4; i++) if (fhs[i].c == c) return -EBUSY;   /* (one transfer at a time a connection) */
    long s = data(c);
    if (s < 0) return s == -EPIPE || s == -ETIMEDOUT ? code_or(c, s) : s;
    long e = cmd(c, write ? "STOR" : "RETR", l->path);
    if (e != 150 && e != 125) { net_close(s); return code_or(c, e); }
    f->c = c; f->s = s;
    *h = f;
    return 0;
}
static long ftp_open(loc_t *l, int write, void **h) { WITH(l, do_open(c, l, write, h)) }
static long ftp_read(void *h, void *buf, size_t n) { fh_t *f = h; return net_recv(f->s, buf, n, TMO); }
static long ftp_write(void *h, const void *buf, size_t n) { fh_t *f = h; long e = net_send(f->s, buf, n); return e < 0 ? e : (long)n; }
static long ftp_close(void *h, int ok)
{
    fh_t *f = h;
    conn_t *c = f->c;
    net_close(f->s);
    memset(f, 0, sizeof *f);
    if (!ok) { cmd(c, "ABOR", 0); drop(c); return 0; }   /* (given up: a new connection next time) */
    return code_or(c, answer(c));
}

const ops_t ftp_ops = { ftp_list, ftp_stat, ftp_mkdir, ftp_remove, ftp_rename, ftp_open, ftp_read, ftp_write, ftp_close };
