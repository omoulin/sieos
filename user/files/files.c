/*
 * files - Files here and on other computers (docs/files.md): this
 * computer's, Windows / Samba shares (smb.c) and FTP servers (ftp.c), with
 * the same commands for all; the desktop's Files window runs it as you
 * (files -S) for everything it does with files.
 *
 *   files ls PLACE                 its entries: d|f, size, time (s since 1970), name; tabs between
 *   files stat PLACE               the same for one
 *   files cp [-n] FROM... TO       copies (folders with all they hold); -n: what is there is kept
 *   files mv [-n] FROM... TO       moves (on one server: renamed; else copied, then removed); -n: not onto a name taken
 *   files rm [-r] PLACE...         removes (-r: a folder and all it holds)
 *   files mkdir PLACE...           new folders
 *   files cat PLACE                a file on the terminal
 *   files places                   the saved places (~/.files): name, place
 *   files save NAME PLACE [PASSWORD]   saves a place (with its password: only you can read ~/.files)
 *   files forget NAME              forgets it
 *   files -S                       commands from the console, one a line, words split by tabs;
 *                                  each answer ends with a line of one \x1e byte
 *
 * A PLACE is a path (/home/alice/x, or relative), or
 *   smb://[DOMAIN;][USER[:PASSWORD]@]HOST[:PORT]/SHARE/PATH   (smb://HOST/: the server's shares)
 *   ftp://[USER[:PASSWORD]@]HOST[:PORT]/PATH                  (no user: anonymous)
 * with %XX for bytes a URL cannot hold. A password not in the place is
 * the saved one for its server and user; else the terminal asks (the
 * window gives it with "pass HOST USER PASSWORD", kept until it ends).
 *
 * Answers for the window: "ok" or "error: words" last; "progress\tDONE\tALL\tNAME"
 * while copying; "ask\tpass\tPLACE" when a password is needed (then the
 * command ends: the window asks, gives "pass", and tries again). SIGINT
 * stops a command between two pieces of a file (the window's Stop).
 *
 * Part of SIEOS. (c) Olivier Moulin. SPDX-License-Identifier: GPL-3.0-only
 */
#include "files.h"

#define BUF (64 << 10)

char why[200];
static volatile sig_atomic_t stop;
static int serve;                       /* -S: the window */
static char home[64];
static buf_t out;

int cancelled(void) { return stop; }
static void on_int(int s) { (void)s; stop = 1; }

static void oput(void *ctx, char c)
{
    buf_t *b = ctx;
    if (b->len + 1 >= b->cap) { size_t n = b->cap ? 2 * b->cap : 1024; char *s = realloc(b->s, n); if (!s) return; b->s = s; b->cap = n; }
    b->s[b->len++] = c; b->s[b->len] = 0;
}
static void outf(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vformat(oput, &out, fmt, ap);
    va_end(ap);
}
static void flush(void) { if (out.len) con_write(out.s, out.len); out.len = 0; }
static void wput(void *ctx, char c) { char *p = ctx; size_t n = strlen(p); if (n + 1 < sizeof why) { p[n] = c; p[n + 1] = 0; } }
void say_why(const char *fmt, ...)
{
    va_list ap;
    why[0] = 0;
    va_start(ap, fmt);
    vformat(wput, why, fmt, ap);
    va_end(ap);
}

void *memchr(const void *s, int c, size_t n)
{
    const unsigned char *p = s;
    for (size_t i = 0; i < n; i++) if (p[i] == (unsigned char)c) return (void *)(p + i);
    return 0;
}
int strncmp(const char *a, const char *b, size_t n)
{
    for (size_t i = 0; i < n; i++) { if (a[i] != b[i]) return (unsigned char)a[i] - (unsigned char)b[i]; if (!a[i]) break; }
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

size_t utf16_of(uint8_t *o, size_t cap, const char *s)
{
    size_t n = 0;
    for (const uint8_t *p = (const uint8_t *)s; *p; ) {
        uint32_t c = *p++;
        if (c >= 0xc0) {
            int k = c >= 0xf0 ? 3 : c >= 0xe0 ? 2 : 1;
            c &= 0x3f >> k;
            for (; k && (*p & 0xc0) == 0x80; k--) c = c << 6 | (*p++ & 0x3f);
        }
        if (c >= 0x10000) {
            if (n + 4 > cap) break;
            c -= 0x10000;
            uint32_t hi = 0xd800 | c >> 10, lo = 0xdc00 | (c & 0x3ff);
            o[n++] = (uint8_t)hi; o[n++] = (uint8_t)(hi >> 8); o[n++] = (uint8_t)lo; o[n++] = (uint8_t)(lo >> 8);
        } else {
            if (n + 2 > cap) break;
            o[n++] = (uint8_t)c; o[n++] = (uint8_t)(c >> 8);
        }
    }
    return n;
}
size_t utf8_of(char *o, size_t cap, const uint8_t *u, size_t n)
{
    size_t k = 0;
    for (size_t i = 0; i + 1 < n + 1 && i + 2 <= n; i += 2) {
        uint32_t c = u[i] | u[i + 1] << 8;
        if (c >= 0xd800 && c < 0xdc00 && i + 4 <= n) {
            uint32_t lo = u[i + 2] | u[i + 3] << 8;
            if (lo >= 0xdc00 && lo < 0xe000) { c = 0x10000 + ((c - 0xd800) << 10) + (lo - 0xdc00); i += 2; }
        }
        if (!c) break;
        char b[4]; int m;
        if (c < 0x80) { b[0] = (char)c; m = 1; }
        else if (c < 0x800) { b[0] = (char)(0xc0 | c >> 6); b[1] = (char)(0x80 | (c & 0x3f)); m = 2; }
        else if (c < 0x10000) { b[0] = (char)(0xe0 | c >> 12); b[1] = (char)(0x80 | (c >> 6 & 0x3f)); b[2] = (char)(0x80 | (c & 0x3f)); m = 3; }
        else { b[0] = (char)(0xf0 | c >> 18); b[1] = (char)(0x80 | (c >> 12 & 0x3f)); b[2] = (char)(0x80 | (c >> 6 & 0x3f)); b[3] = (char)(0x80 | (c & 0x3f)); m = 4; }
        if (k + (size_t)m >= cap) break;
        memcpy(o + k, b, (size_t)m); k += (size_t)m;
    }
    if (cap) o[k] = 0;
    return k;
}
int64_t filetime_s(uint64_t ft) { return ft > 116444736000000000ULL ? (int64_t)((ft - 116444736000000000ULL) / 10000000) : 0; }

/* ---- This computer's files. */
static long local_list(loc_t *l, each_fn f, void *ctx)
{
    long h = fs_open(l->path, FS_RDONLY | FS_DIRECTORY, 0);
    if (h < 0) return h;
    static char buf[4096];
    uint64_t cur = 0;
    long n, e = 0;
    while ((n = fs_readdir(h, &cur, buf, sizeof buf)) > 0) {
        const char *p = buf, *end = buf + n;
        char name[256];
        int type;
        uint64_t ino;
        while (fs_dirent(&p, end, &ino, &type, name)) {
            if (!strcmp(name, ".") || !strcmp(name, "..")) continue;
            fent_t fe;
            memset(&fe, 0, sizeof fe);
            strlcpy(fe.name, name, sizeof fe.name);
            char path[1024];
            size_t k = strlcpy(path, l->path, sizeof path);
            if (k && path[k - 1] != '/') path[k++] = '/';
            strlcpy(path + k, name, sizeof path - k);
            siefs_stat_t st;
            if (fs_stat(path, &st, 0) == 0) { fe.dir = (st.mode & 0170000) == 0040000; fe.size = fe.dir ? 0 : st.size; fe.mtime = st.mtime / 1000000000; }
            else fe.dir = type == 4;
            if (f(&fe, ctx)) { e = 1; break; }
        }
        if (e) break;
    }
    fs_close(h);
    return n < 0 ? n : 0;
}
static long local_stat(loc_t *l, fent_t *e)
{
    siefs_stat_t st;
    long r = fs_stat(l->path, &st, 0);
    if (r < 0) return r;
    memset(e, 0, sizeof *e);
    const char *bn = strrchr(l->path, '/');
    strlcpy(e->name, bn && bn[1] ? bn + 1 : l->path, sizeof e->name);
    e->dir = (st.mode & 0170000) == 0040000;
    e->size = e->dir ? 0 : st.size;
    e->mtime = st.mtime / 1000000000;
    return 0;
}
static long local_mkdir(loc_t *l) { return fs_mkdir(l->path, 0755); }
static long local_remove(loc_t *l, int dir) { return dir ? fs_rmdir(l->path) : fs_unlink(l->path); }
static long local_rename(loc_t *a, loc_t *b) { return fs_rename(a->path, b->path); }
typedef struct { int used; long h; uint64_t off; } lh_t;
static lh_t lhs[4];
static long local_open(loc_t *l, int write, void **h)
{
    lh_t *f = 0;
    for (int i = 0; i < 4 && !f; i++) if (!lhs[i].used) f = &lhs[i];   /* (a handle may be 0) */
    if (!f) return -EMFILE;
    long r = fs_open(l->path, write ? FS_WRONLY | FS_CREAT | FS_TRUNC : FS_RDONLY, 0644);
    if (r < 0) return r;
    f->used = 1; f->h = r; f->off = 0;
    *h = f;
    return 0;
}
static long local_read(void *h, void *buf, size_t n)
{
    lh_t *f = h;
    long r = fs_read(f->h, f->off, buf, n);
    if (r > 0) f->off += (uint64_t)r;
    return r;
}
static long local_write(void *h, const void *buf, size_t n)
{
    lh_t *f = h;
    long r = fs_write(f->h, f->off, buf, n);
    if (r > 0) f->off += (uint64_t)r;
    return r < 0 ? r : r != (long)n ? -ENOSPC : r;
}
static long local_close(void *h, int ok) { lh_t *f = h; (void)ok; long r = fs_close(f->h); f->used = 0; return r; }
const ops_t local_ops = { local_list, local_stat, local_mkdir, local_remove, local_rename, local_open, local_read, local_write, local_close };

static const ops_t *ops(const loc_t *l) { return l->kind == L_SMB ? &smb_ops : l->kind == L_FTP ? &ftp_ops : &local_ops; }

/* ---- Places: parsing, the saved ones, passwords. */
static int hexd(int c) { return c >= '0' && c <= '9' ? c - '0' : (c | 32) >= 'a' && (c | 32) <= 'f' ? (c | 32) - 'a' + 10 : -1; }
static void unesc(char *d, size_t cap, const char *s, size_t n)
{
    size_t k = 0;
    for (size_t i = 0; i < n && k + 1 < cap; i++) {
        if (s[i] == '%' && i + 2 < n && hexd(s[i + 1]) >= 0 && hexd(s[i + 2]) >= 0) { d[k++] = (char)(hexd(s[i + 1]) << 4 | hexd(s[i + 2])); i += 2; }
        else d[k++] = s[i];
    }
    d[k] = 0;
}
static void normalize(char *p)          /* "a//b/./c/../d/" -> "a/b/d" (in place) */
{
    char *seg[96]; int n = 0;
    int abs = p[0] == '/';
    static char tmp[1024];
    strlcpy(tmp, p, sizeof tmp);
    for (char *s = tmp; *s; ) {
        while (*s == '/') s++;
        if (!*s) break;
        char *e = s;
        while (*e && *e != '/') e++;
        if (*e) *e++ = 0;
        if (!strcmp(s, ".")) ;
        else if (!strcmp(s, "..")) { if (n) n--; }
        else if (n < 96) seg[n++] = s;
        s = e;
    }
    size_t k = 0;
    if (abs) p[k++] = '/';
    for (int i = 0; i < n; i++) {
        if (i) p[k++] = '/';
        size_t m = strlen(seg[i]);
        memcpy(p + k, seg[i], m); k += m;
    }
    p[k] = 0;
}
static int lookup_pass(loc_t *l);
static char given[8][3][128];           /* the window's "pass": host, user, password */

static long parse(const char *s, loc_t *l)
{
    memset(l, 0, sizeof *l);
    if (!strncmp(s, "smb://", 6) || !strncmp(s, "ftp://", 6)) {
        l->kind = s[0] == 's' ? L_SMB : L_FTP;
        s += 6;
        const char *slash = strchr(s, '/');
        size_t al = slash ? (size_t)(slash - s) : strlen(s);
        const char *at = 0;
        for (size_t i = 0; i < al; i++) if (s[i] == '@') at = s + i;
        const char *h = s;
        if (at) {
            const char *u = s, *colon = memchr(s, ':', (size_t)(at - s)), *semi = memchr(s, ';', (size_t)(at - s));
            if (semi && l->kind == L_SMB) { unesc(l->domain, sizeof l->domain, s, (size_t)(semi - s)); u = semi + 1; }
            const char *ue = colon && colon > u ? colon : at;
            unesc(l->user, sizeof l->user, u, (size_t)(ue - u));
            if (colon && colon > u) unesc(l->pass, sizeof l->pass, colon + 1, (size_t)(at - colon - 1));
            h = at + 1;
        }
        const char *he = s + al, *pc = memchr(h, ':', (size_t)(he - h));
        unesc(l->host, sizeof l->host, h, (size_t)((pc ? pc : he) - h));
        if (pc) { char pn[8]; unesc(pn, sizeof pn, pc + 1, (size_t)(he - pc - 1)); long v = strnum(pn); if (v <= 0 || v > 65535) return -EINVAL; l->port = (uint16_t)v; }
        if (!l->host[0]) return -EINVAL;
        char path[1024];
        unesc(path, sizeof path, slash ? slash : "/", strlen(slash ? slash : "/"));
        normalize(path);
        if (l->kind == L_SMB) {
            const char *p = path + (path[0] == '/');
            const char *e = strchr(p, '/');
            size_t sl = e ? (size_t)(e - p) : strlen(p);
            if (sl >= sizeof l->share) return -ENAMETOOLONG;
            memcpy(l->share, p, sl); l->share[sl] = 0;
            strlcpy(l->path, e ? e + 1 : "", sizeof l->path);
        } else strlcpy(l->path, path[0] ? path : "/", sizeof l->path);
        static int looking;                 /* (lookup_pass parses the saved places: not again from there) */
        if (!l->pass[0] && l->user[0] && !looking) { looking = 1; lookup_pass(l); looking = 0; }
        return 0;
    }
    l->kind = L_LOCAL;
    if (s[0] == '~' && (s[1] == '/' || !s[1])) { size_t k = strlcpy(l->path, home, sizeof l->path); strlcpy(l->path + k, s + 1, sizeof l->path - k); }
    else if (s[0] != '/') { const char *cw = fs_getcwd(); size_t k = strlcpy(l->path, cw ? cw : "/", sizeof l->path); if (k && l->path[k - 1] != '/') l->path[k++] = '/'; strlcpy(l->path + k, s, sizeof l->path - k); }
    else strlcpy(l->path, s, sizeof l->path);
    normalize(l->path);
    if (!l->path[0]) strlcpy(l->path, "/", sizeof l->path);
    return 0;
}
static void child(const loc_t *d, const char *name, loc_t *c)     /* d/name */
{
    *c = *d;
    size_t k = strlen(c->path);
    if (d->kind == L_SMB && !d->share[0]) { strlcpy(c->share, name, sizeof c->share); return; }
    if (k && c->path[k - 1] != '/') c->path[k++] = '/';
    strlcpy(c->path + k, name, sizeof c->path - k);
}
static const char *leaf(const loc_t *l)
{
    if (l->kind == L_SMB && !l->path[0]) return l->share[0] ? l->share : l->host;
    const char *b = strrchr(l->path, '/');
    return b && b[1] ? b + 1 : b ? (l->kind == L_LOCAL ? "/" : l->host) : l->path;
}

/* ~/.files: lines "NAME\tPLACE[\tPASSWORD]" (only yours to read). */
static char *saved(size_t *n)
{
    char p[96];
    strlcpy(p, home, sizeof p);
    strlcpy(p + strlen(p), "/.files", sizeof p - strlen(p));
    return file_get(p, n);
}
static long save_all(const char *text, size_t n)
{
    char p[96], t[104];
    strlcpy(p, home, sizeof p);
    strlcpy(p + strlen(p), "/.files", sizeof p - strlen(p));
    strlcpy(t, p, sizeof t); strlcpy(t + strlen(t), ".new", sizeof t - strlen(t));
    long h = fs_open(t, FS_WRONLY | FS_CREAT | FS_TRUNC, 0600);
    if (h < 0) return h;
    long e = n ? fs_write(h, 0, text, n) : 0;
    fs_close(h);
    fs_chmod(t, 0600);
    return e < 0 ? e : fs_rename(t, p);
}
static int lookup_pass(loc_t *l)
{
    for (int i = 0; i < 8; i++)
        if (given[i][0][0] && !strcmp(given[i][0], l->host) && !strcmp(given[i][1], l->user)) { strlcpy(l->pass, given[i][2], sizeof l->pass); return 1; }
    size_t n;
    char *f = saved(&n);
    int found = 0;
    for (char *s = f; s && *s && !found; ) {
        char *e = strchr(s, '\n');
        if (e) *e = 0;
        char *t1 = strchr(s, '\t'), *t2 = t1 ? strchr(t1 + 1, '\t') : 0;
        if (t2) {
            *t2 = 0;
            loc_t o;
            char pass[128];
            strlcpy(pass, t2 + 1, sizeof pass);
            if (!parse(t1 + 1, &o) && o.kind == l->kind && !strcmp(o.host, l->host) && !strcmp(o.user, l->user)) { strlcpy(l->pass, pass, sizeof l->pass); found = 1; }
            wipe(pass, sizeof pass);
        }
        s = e ? e + 1 : 0;
    }
    if (f) { wipe(f, n); free(f); }
    return found;
}
static void place_text(const loc_t *l, char *o, size_t cap)    /* a place without its password */
{
    if (l->kind == L_LOCAL) { strlcpy(o, l->path, cap); return; }
    size_t k = strlcpy(o, l->kind == L_SMB ? "smb://" : "ftp://", cap);
    if (l->domain[0]) { k += strlcpy(o + k, l->domain, cap - k); if (k < cap - 1) o[k++] = ';'; }
    if (l->user[0]) { k += strlcpy(o + k, l->user, cap - k); if (k < cap - 1) o[k++] = '@'; }
    k += strlcpy(o + k, l->host, cap - k);
    if (l->port) { char pn[8]; int m = 0, v = l->port; char r[8]; while (v) { r[m++] = (char)('0' + v % 10); v /= 10; } pn[0] = ':'; for (int i = 0; i < m; i++) pn[1 + i] = r[m - 1 - i]; pn[m + 1] = 0; k += strlcpy(o + k, pn, cap - k); }
    if (k < cap - 1) o[k++] = '/';
    if (l->kind == L_SMB && l->share[0]) { k += strlcpy(o + k, l->share, cap - k); if (l->path[0] && k < cap - 1) o[k++] = '/'; }
    strlcpy(o + k, l->path + (l->path[0] == '/'), cap - k);
}

/* A server that wants a password: the terminal asks; the window is told. */
static int need_pass(loc_t *l)
{
    if (l->kind == L_LOCAL || !l->user[0]) return 0;
    char p[1024];
    place_text(l, p, sizeof p);
    if (serve) { outf("ask\tpass\t%s\n", p); return 0; }
    outf("password for %s@%s: ", l->user, l->host);
    flush();
    con_echo(0);
    char a[128];
    long n = con_read(a, sizeof a - 1);
    con_echo(1);
    outf("\n");
    if (n <= 0) return 0;
    a[n] = 0;
    while (n && (a[n - 1] == '\n' || a[n - 1] == '\r')) a[--n] = 0;
    strlcpy(l->pass, a, sizeof l->pass);
    for (int i = 0; i < 8; i++) if (!given[i][0][0] || i == 7) {
        strlcpy(given[i][0], l->host, 128); strlcpy(given[i][1], l->user, 128); strlcpy(given[i][2], a, 128); break;
    }
    wipe(a, sizeof a);
    return 1;
}
/* A user without a password: asked first (a failed login may count against the account). */
#define TRY(l, call) ({ long r__ = -EPERM; \
    int ask__ = (l)->kind != L_LOCAL && (l)->user[0] && !(l)->pass[0] && !need_pass(l); \
    if (ask__) say_why("a password is needed"); \
    if (!ask__) r__ = (call); \
    r__; })

/* ---- The commands. */
static long err(long e, const loc_t *l)
{
    char p[1024];
    place_text(l, p, sizeof p);
    if (!why[0]) {
        static const struct { int e; const char *s; } t[] = {
            { ENOENT, "no such file or folder" }, { EACCES, "not allowed" }, { EPERM, "not allowed" },
            { EEXIST, "it is already there" }, { ENOTEMPTY, "the folder is not empty" }, { EISDIR, "it is a folder" },
            { ENOTDIR, "not a folder" }, { ENOSPC, "the disk is full" }, { EROFS, "read only" }, { EINTR, "stopped" },
            { ENAMETOOLONG, "the name is too long" }, { EBUSY, "in use" }, { EINVAL, "not possible" }, { EXDEV, "another disk" },
        };
        const char *m = 0;
        for (size_t i = 0; i < sizeof t / sizeof *t && !m; i++) if (-e == t[i].e) m = t[i].s;
        if (m) say_why("%s", m);
        else { const char *n = net_strerror(e); if (strcmp(n, "error")) say_why("%s", n); else say_why("error %ld", -e); }
    }
    outf("error: %s: %s\n", p, why);
    why[0] = 0;
    return e;
}
static void ent_line(const fent_t *e) { outf("%c\t%lu\t%ld\t%s\n", e->dir ? 'd' : 'f', (unsigned long)e->size, (long)e->mtime, e->name); }
static int print_ent(const fent_t *e, void *ctx) { (void)ctx; ent_line(e); if (out.len > 8192) flush(); return 0; }

typedef struct { fent_t *v; int n, cap; } fl_t;
static int collect(const fent_t *e, void *ctx)
{
    fl_t *f = ctx;
    if (f->n == f->cap) { int c = f->cap ? 2 * f->cap : 64; fent_t *v = realloc(f->v, (size_t)c * sizeof *v); if (!v) return 1; f->v = v; f->cap = c; }
    f->v[f->n++] = *e;
    return 0;
}

static uint64_t done_all, total_all;
static long last_shown;
static void progress(const char *name, int force)
{
    long now = (long)(sys_time(0) / 100000000);              /* (tenths of a second) */
    if (!force && now == last_shown) return;
    last_shown = now;
    if (serve) { outf("progress\t%lu\t%lu\t%s\n", (unsigned long)done_all, (unsigned long)total_all, name); flush(); }
}
static long size_of(loc_t *l, const fent_t *e, uint64_t *sum)  /* what a copy will carry */
{
    if (!e->dir) { *sum += e->size; return 0; }
    fl_t f = { 0 };
    long r = ops(l)->list(l, collect, &f);
    for (int i = 0; i < f.n && r >= 0 && !stop; i++) { loc_t c; child(l, f.v[i].name, &c); r = size_of(&c, &f.v[i], sum); }
    free(f.v);
    return r;
}
static long copy_file(loc_t *a, loc_t *b, const fent_t *ea)
{
    static uint8_t *buf;
    if (!buf && !(buf = malloc(BUF))) return -ENOMEM;
    void *ha, *hb;
    long e = ops(a)->open(a, 0, &ha);
    if (e < 0) return err(e, a);
    if ((e = ops(b)->open(b, 1, &hb)) < 0) { ops(a)->close(ha, 0); return err(e, b); }
    long r;
    int ok = 1;
    loc_t *bad = 0;
    while ((r = ops(a)->read(ha, buf, BUF)) > 0) {
        long w = ops(b)->write(hb, buf, (size_t)r);
        if (w < 0) { r = w; bad = b; break; }
        done_all += (uint64_t)r;
        progress(ea->name, 0);
        if (stop) { r = -EINTR; break; }
    }
    if (r < 0 && !bad) bad = a;
    if (r < 0) ok = 0;
    long c1 = ops(a)->close(ha, ok), c2 = ops(b)->close(hb, ok);
    if (r < 0) { if (r != -EINTR) err(r, bad); ops(b)->remove(b, 0); return r; }   /* (no half file left) */
    if (c2 < 0) { ops(b)->remove(b, 0); return err(c2, b); }
    (void)c1;
    return 0;
}
static long copy_tree(loc_t *a, loc_t *b, const fent_t *ea, int keep)
{
    if (stop) return -EINTR;
    fent_t eb;
    int there = ops(b)->stat(b, &eb) == 0;
    why[0] = 0;
    if (!ea->dir) {
        if (there && keep) return 0;
        if (there && eb.dir) { say_why("a folder of that name is there"); return err(-EISDIR, b); }
        return copy_file(a, b, ea);
    }
    if (!there) { long e = ops(b)->mkdir(b); if (e < 0) return err(e, b); }
    else if (!eb.dir) { say_why("a file of that name is there"); return err(-ENOTDIR, b); }
    fl_t f = { 0 };
    long r = ops(a)->list(a, collect, &f);
    if (r < 0) { free(f.v); return err(r, a); }
    for (int i = 0; i < f.n && r >= 0; i++) {
        loc_t ca, cb;
        child(a, f.v[i].name, &ca);
        child(b, f.v[i].name, &cb);
        r = copy_tree(&ca, &cb, &f.v[i], keep);
    }
    free(f.v);
    return r;
}
static long remove_tree(loc_t *l, const fent_t *e)
{
    if (stop) return -EINTR;
    if (e->dir) {
        fl_t f = { 0 };
        long r = ops(l)->list(l, collect, &f);
        if (r < 0) { free(f.v); return err(r, l); }
        for (int i = 0; i < f.n && r >= 0; i++) { loc_t c; child(l, f.v[i].name, &c); r = remove_tree(&c, &f.v[i]); }
        free(f.v);
        if (r < 0) return r;
    }
    long r = ops(l)->remove(l, e->dir);
    if (r < 0) return err(r, l);
    if (serve) { outf("removed\t%s\n", e->name); progress(e->name, 0); }
    return 0;
}
static int same_server(const loc_t *a, const loc_t *b)
{
    if (a->kind != b->kind) return 0;
    if (a->kind == L_LOCAL) return 1;
    return !strcmp(a->host, b->host) && a->port == b->port && !strcmp(a->user, b->user) &&
           (a->kind != L_SMB || !strcmp(a->share, b->share));
}
static int inside(const loc_t *a, const loc_t *b)      /* b is a, or in it */
{
    if (!same_server(a, b)) return 0;
    size_t n = strlen(a->path);
    return !strncmp(a->path, b->path, n) && (b->path[n] == '/' || !b->path[n] || (n && a->path[n - 1] == '/'));
}

/* cp / mv: FROM... TO; TO a folder that is there (or more than one FROM): into it. */
static long transfer(int ac, char **av, int move, int keep)
{
    if (ac < 2) { outf("error: usage: files %s FROM... TO\n", move ? "mv" : "cp"); return -EINVAL; }
    static loc_t to, from;
    if (parse(av[ac - 1], &to)) { outf("error: %s: not a place\n", av[ac - 1]); return -EINVAL; }
    fent_t et;
    long e = TRY(&to, ops(&to)->stat(&to, &et));
    int into = e == 0 && et.dir;
    if (e < 0 && e != -ENOENT) return err(e, &to);
    if (ac > 2 && !into) { outf("error: %s: not a folder\n", av[ac - 1]); return -ENOTDIR; }
    why[0] = 0;
    done_all = total_all = 0;
    fent_t *ef = malloc((size_t)(ac - 1) * sizeof *ef);
    if (!ef) return -ENOMEM;
    for (int i = 0; i < ac - 1 && e >= -ENOENT; i++) {                      /* sizes first (for the progress) */
        parse(av[i], &from);
        if ((e = TRY(&from, ops(&from)->stat(&from, &ef[i]))) < 0) { free(ef); return err(e, &from); }
        if (serve) size_of(&from, &ef[i], &total_all);
    }
    long r = 0;
    for (int i = 0; i < ac - 1 && r >= 0 && !stop; i++) {
        loc_t dst = to;
        parse(av[i], &from);
        if (into) child(&to, leaf(&from), &dst);
        if (inside(&from, &dst)) { outf("error: %s: a folder into itself\n", av[i]); r = -EINVAL; break; }
        if (move && keep) {                                  /* (mv -n: a name taken there, the source stays) */
            fent_t ex;
            int taken = ops(&dst)->stat(&dst, &ex) == 0;
            why[0] = 0;
            if (taken) continue;
        }
        if (same_server(&from, &dst) && !strcmp(from.path, dst.path)) {
            if (move) continue;
            outf("error: %s: it is already there\n", av[i]); r = -EEXIST; break;
        }
        if (move && same_server(&from, &dst)) {
            fent_t ed;
            if (ops(&dst)->stat(&dst, &ed) == 0) { say_why("something of that name is there"); r = err(-EEXIST, &dst); break; }
            why[0] = 0;
            if ((r = ops(&from)->rename(&from, &dst)) == 0) { done_all += ef[i].dir ? 0 : ef[i].size; continue; }
            if (r != -EXDEV) { err(r, &from); break; }
            why[0] = 0;
        }
        if ((r = copy_tree(&from, &dst, &ef[i], keep)) >= 0 && move) r = remove_tree(&from, &ef[i]);
    }
    free(ef);
    if (stop && r >= 0) r = -EINTR;
    if (r == -EINTR) outf("error: stopped\n");
    progress("", 1);
    return r;
}

static long command(int ac, char **av)
{
    loc_t l;
    const char *cmd = ac ? av[0] : "";
    long e = 0;
    stop = 0;
    why[0] = 0;
    if (!strcmp(cmd, "ls") || !strcmp(cmd, "stat")) {
        if (parse(ac > 1 ? av[1] : ".", &l)) { outf("error: not a place\n"); return -EINVAL; }
        if (cmd[0] == 'l') e = TRY(&l, ops(&l)->list(&l, print_ent, 0));
        else { fent_t fe; if ((e = TRY(&l, ops(&l)->stat(&l, &fe))) == 0) ent_line(&fe); }
        if (e < 0) return err(e, &l);
    } else if (!strcmp(cmd, "cp") || !strcmp(cmd, "mv")) {
        int keep = ac > 1 && !strcmp(av[1], "-n");
        e = transfer(ac - 1 - keep, av + 1 + keep, cmd[0] == 'm', keep);
    } else if (!strcmp(cmd, "rm")) {
        int rec = ac > 1 && !strcmp(av[1], "-r");
        for (int i = 1 + rec; i < ac && e >= 0 && !stop; i++) {
            fent_t fe;
            if (parse(av[i], &l)) { outf("error: %s: not a place\n", av[i]); return -EINVAL; }
            if ((e = TRY(&l, ops(&l)->stat(&l, &fe))) < 0) return err(e, &l);
            if (fe.dir && !rec) { outf("error: %s: a folder (rm -r)\n", av[i]); return -EISDIR; }
            if ((l.kind == L_LOCAL && !strcmp(l.path, "/")) || (l.kind == L_SMB && !l.path[0]) || (l.kind == L_FTP && !strcmp(l.path, "/"))) { outf("error: %s: not that one\n", av[i]); return -EPERM; }
            e = remove_tree(&l, &fe);
        }
        if (stop && e >= 0) { outf("error: stopped\n"); e = -EINTR; }
    } else if (!strcmp(cmd, "mkdir")) {
        for (int i = 1; i < ac && e >= 0; i++) {
            if (parse(av[i], &l)) { outf("error: %s: not a place\n", av[i]); return -EINVAL; }
            if ((e = TRY(&l, ops(&l)->mkdir(&l))) < 0) return err(e, &l);
        }
    } else if (!strcmp(cmd, "cat")) {
        void *h;
        if (ac < 2 || parse(av[1], &l)) { outf("error: usage: files cat PLACE\n"); return -EINVAL; }
        if ((e = TRY(&l, ops(&l)->open(&l, 0, &h))) < 0) return err(e, &l);
        static char buf[BUF];
        long r;
        flush();
        while ((r = ops(&l)->read(h, buf, sizeof buf)) > 0 && !stop) con_write(buf, (size_t)r);
        ops(&l)->close(h, r >= 0);
        if (r < 0) return err(r, &l);
    } else if (!strcmp(cmd, "places")) {
        size_t n;
        char *f = saved(&n);
        for (char *s = f; s && *s; ) {
            char *nl = strchr(s, '\n');
            if (nl) *nl = 0;
            char *t1 = strchr(s, '\t'), *t2 = t1 ? strchr(t1 + 1, '\t') : 0;
            if (t2) *t2 = 0;
            if (t1) { *t1 = 0; outf("%s\t%s\t%s\n", s, t1 + 1, t2 ? "saved" : ""); }
            s = nl ? nl + 1 : 0;
        }
        if (f) { wipe(f, n); free(f); }
    } else if (!strcmp(cmd, "save") || !strcmp(cmd, "forget")) {
        int sv = cmd[0] == 's';
        if (ac < (sv ? 3 : 2) || strchr(av[1], '\n') || (sv && (strchr(av[2], '\t') || strchr(av[2], '\n') || parse(av[2], &l))) ||
            (sv && ac > 3 && strchr(av[3], '\n'))) { outf("error: usage: files save NAME PLACE [PASSWORD] | forget NAME\n"); return -EINVAL; }
        size_t n;
        char *f = saved(&n);
        buf_t nb = { 0 };
        int found = 0;
        for (char *s = f; s && *s; ) {
            char *nl = strchr(s, '\n');
            size_t k = nl ? (size_t)(nl - s) : strlen(s);
            char *t1 = memchr(s, '\t', k);
            int same = t1 && (size_t)(t1 - s) == strlen(av[1]) && !strncmp(s, av[1], (size_t)(t1 - s));
            if (same) found = 1;
            if (!same) { for (size_t i = 0; i < k; i++) oput(&nb, s[i]); oput(&nb, '\n'); }
            s = nl ? nl + 1 : 0;
        }
        if (sv) {
            char p[1024];
            place_text(&l, p, sizeof p);
            for (const char *q = av[1]; *q; q++) oput(&nb, *q == '\t' ? ' ' : *q);
            oput(&nb, '\t');
            for (const char *q = p; *q; q++) oput(&nb, *q);
            const char *pw = ac > 3 ? av[3] : l.pass;
            if (pw[0]) { oput(&nb, '\t'); for (const char *q = pw; *q; q++) oput(&nb, *q); }
            oput(&nb, '\n');
        }
        if (!sv && !found) { outf("error: no place %s\n", av[1]); e = -ENOENT; }
        else if ((e = save_all(nb.s ? nb.s : "", nb.len)) < 0) outf("error: ~/.files: %s\n", net_strerror(e));
        if (f) { wipe(f, n); free(f); }
        if (nb.s) { wipe(nb.s, nb.len); free(nb.s); }
    } else if (!strcmp(cmd, "pass") && serve && ac >= 4) {   /* the window: HOST USER PASSWORD */
        int i = 0;
        while (i < 7 && given[i][0][0] && (strcmp(given[i][0], av[1]) || strcmp(given[i][1], av[2]))) i++;
        strlcpy(given[i][0], av[1], 128); strlcpy(given[i][1], av[2], 128); strlcpy(given[i][2], av[3], 128);
    } else {
        outf("error: usage: files ls|stat PLACE | cp [-n] FROM... TO | mv [-n] FROM... TO | rm [-r] PLACE... | mkdir PLACE... | "
             "cat PLACE | places | save NAME PLACE [PASSWORD] | forget NAME\n");
        return -EINVAL;
    }
    if (e >= 0 && serve) outf("ok\n");
    return e;
}

int main(int argc, char **argv)
{
    mk_ident_t me;
    acct_user_t u;
    if (sys_ident(0, &me) < 0 || acct_user(0, me.uid, &u)) { printf("files: who are you?\n"); return 1; }
    strlcpy(home, u.home, sizeof home);
    signal(SIGINT, on_int);
    if (argc < 2 || strcmp(argv[1], "-S")) {
        long e = command(argc - 1, argv + 1);
        flush();
        return e < 0;
    }
    serve = 1;
    static char line[4096], *av[64];
    for (;;) {                                           /* serve: a line, an answer, \x1e */
        long n = con_read(line, sizeof line - 1);
        if (n <= 0) { if (n == -EINTR) continue; return 0; }
        line[n] = 0;
        if (n && line[n - 1] == '\n') line[--n] = 0;
        int ac = 0;
        for (char *p = line; *p && ac < 64; ) { av[ac++] = p; p = strchr(p, '\t'); if (!p) break; *p++ = 0; }
        command(ac, av);
        outf("\x1e\n");
        flush();
        wipe(line, sizeof line);
    }
}
