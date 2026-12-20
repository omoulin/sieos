/*
 * pkg - Add-on packages (docs/packages.md): the browser, Python, the
 * assistant's model, Scriptures... are not in the base system; each is one
 * package file, made by the build (make pkg-web...; tools/pkg.py says the
 * format: a manifest, then the files' data in zlib pieces).
 *
 *   pkg search [WORD]      the repository's packages (all, or those with WORD)
 *   pkg install NAME       install a package from the repository
 *   pkg install FILE|URL   ... or from a file, or http(s)://...:
 *                          each file's SHA-256 checked against the manifest;
 *                          what it replaces of an older version goes first;
 *                          another package it stands in for ("replaces NAME":
 *                          model-large, model) goes once it is installed
 *   pkg upgrade [NAME]     the installed packages (or one) that the
 *                          repository has a newer version of
 *   pkg remove NAME        remove exactly what it installed
 *   pkg list               the installed packages
 *   pkg -p ...             says how far it is ("progress N", 0 to 1000): the
 *                          Packages window (user/packages) runs it so
 *
 * What a package installed is recorded in /etc/pkg/NAME (its manifest, with
 * the directories it made). A file two packages carry (a font) stays until
 * the last one goes. Root only, but list and search.
 *
 * The repository is a folder on a web server, https://www.sieos.org/repo
 * (or the "repo URL" line of /etc/pkg.conf): ARCH/packages.txt, its index,
 * and the package files it names, each with its size and SHA-256 (made by
 * make repo). HTTPS says the index is the right one, the index that each
 * package is.
 *
 * Part of SIEOS. (c) Olivier Moulin. SPDX-License-Identifier: GPL-3.0-only
 */
#include "net.h"
#include <mk/crypto.h>
#include <mk/zlib.h>

#define PIECE  (1 << 20)
#define MAXMAN (64 << 10)
#define REC    "/etc/pkg/"
#define CONF   "/etc/pkg.conf"
#define NEWPKG "/etc/pkg.new"                       /* an upgrade, downloaded whole before the old version goes */
#define REPO   "https://www.sieos.org/repo"
#ifdef __aarch64__
#define ARCH   "arm64"
#else
#define ARCH   "x86_64"
#endif

/* ---- What it says, to its terminal. One that is gone (its window closed) must
 * not stop an installation halfway: never waited for, what is said is lost. */
static char sb[256];
static size_t sn;
static void flush(void)
{
    static char name[16];
    static long port, chan;
    if (!name[0]) {
        mk_ident_t id;
        strlcpy(name, sys_ident(0, &id) || !id.console[0] ? "console" : id.console, sizeof name);
        char *h = strchr(name, '#');
        if (h) { *h = 0; chan = strnum(h + 1); }
        port = port_find(name);
    }
    msg_t m = { .w = { CON_WRITE, 0, 0, (uint64_t)chan }, .sbuf = sb, .slen = sn };
    if (sn && port > 0 && ipc_call(port, &m) < 0) port = 0;
    sn = 0;
}
static void put(void *ctx, char c) { (void)ctx; sb[sn++] = c; if (sn == sizeof sb) flush(); }
static __attribute__((format(printf, 1, 2))) void say(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vformat(put, 0, fmt, ap);
    va_end(ap);
    flush();
}

/* -p: "progress N" lines, 0 to 1000 for each package (the Packages window's bar) */
static int show, pbase, pspan = 1000, plast;
static uint64_t pdone, ptotal;
static void phase(int base, int span) { pbase = base; pspan = span; }
static void total(long n) { ptotal = n > 0 ? (uint64_t)n : 0; pdone = 0; plast = -1; }
static void progress(uint64_t n)
{
    if (!show || !ptotal) return;
    pdone = pdone + n < ptotal ? pdone + n : ptotal;
    int v = pbase + (int)((uint64_t)pspan * pdone / ptotal);
    if (v != plast) say("progress %d\n", plast = v);
}

/* ---- the package's bytes: a file, or an HTTP(S) response's body */
static http_t http;
static long fh = -1;
static uint64_t foff;
static uint8_t rb[32768];
static size_t rpos, rlen;
static sha_t psha;                                  /* of all its bytes read so far */

static long more(void)                              /* the next bytes, into rb -> how many, 0 at the end, < 0 */
{
    long r = fh >= 0 ? fs_read(fh, foff, rb, sizeof rb) : http_read(&http, rb, sizeof rb);
    rpos = rlen = 0;
    if (r <= 0) return r;
    sha_update(&psha, rb, (size_t)r);
    foff += (uint64_t)r; rlen = (size_t)r;
    return r;
}

static int src_open(const char *src)                /* a path or a URL -> 0, or 1 (said why) */
{
    foff = 0; rpos = rlen = 0; fh = -1;
    sha_init(&psha, SHA256);
    if (!memcmp(src, "http://", 7) || !memcmp(src, "https://", 8)) {
        long e = http_request(&http, "GET", src, 0, 0, 0, 0, 0);
        if (e >= 0 && http.status == 200) return 0;
        if (e < 0) say("pkg: %s: %s\n", src, net_strerror(e));
        else { say("pkg: %s: %s (HTTP status %d)\n", src, http.status == 404 ? "not found" : "refused", http.status); http_close(&http); }
        return 1;
    }
    if ((fh = fs_open(src, FS_RDONLY, 0)) < 0) { say("pkg: %s: cannot read\n", src); return 1; }
    return 0;
}

static void src_close(void)
{
    if (fh >= 0) fs_close(fh); else http_close(&http);
    fh = -1;
}

static void hexsha(sha_t *s, char hex[65])
{
    uint8_t d[32];
    sha_final(s, d);
    for (int i = 0; i < 32; i++) { hex[2 * i] = "0123456789abcdef"[d[i] >> 4]; hex[2 * i + 1] = "0123456789abcdef"[d[i] & 15]; }
    hex[64] = 0;
}

static int get(void *out, size_t n)                 /* exactly n bytes -> 0, or -1 */
{
    for (uint8_t *o = out; n; ) {
        if (rpos == rlen && more() <= 0) return -1;
        size_t k = rlen - rpos < n ? rlen - rpos : n;
        memcpy(o, rb + rpos, k);
        rpos += k; o += k; n -= k;
    }
    return 0;
}

/* ---- manifests: "key word word...\n" lines */
static char *word(char **p)                         /* the next word of a line (cut there) */
{
    char *w = *p;
    while (**p && **p != ' ') (*p)++;
    if (**p) *(*p)++ = 0;
    return w;
}

static char *field(const char *m, const char *key, char *out, size_t n)   /* "key VALUE" -> VALUE */
{
    size_t k = strlen(key);
    out[0] = 0;
    for (const char *p = m; *p; p = strchr(p, '\n') ? strchr(p, '\n') + 1 : p + strlen(p))
        if (!memcmp(p, key, k) && p[k] == ' ') {
            size_t i = 0;
            for (p += k + 1; *p && *p != '\n' && i < n - 1; ) out[i++] = *p++;
            out[i] = 0;
            break;
        }
    return out;
}

static char *slurp(const char *path)                /* a whole (small) file, 0-terminated */
{
    long h = fs_open(path, FS_RDONLY, 0);
    if (h < 0) return 0;
    char *b = malloc(MAXMAN + 1);
    long n = b ? fs_read(h, 0, b, MAXMAN) : -1;
    fs_close(h);
    if (n < 0) { free(b); return 0; }
    b[n] = 0;
    return b;
}

/* Does an installed package other than `skip` list path (a file or a link)? */
static int owned(const char *path, const char *skip)
{
    long h = fs_open(REC, FS_RDONLY | FS_DIRECTORY, 0);
    if (h < 0) return 0;
    static char buf[4096];
    char name[256], rec[300];
    uint64_t cs = 0, ino;
    int type, found = 0;
    long n;
    size_t pl = strlen(path);
    while (!found && (n = fs_readdir(h, &cs, buf, sizeof buf)) > 0)
        for (const char *p = buf; !found && fs_dirent(&p, buf + n, &ino, &type, name); ) {
            if (type != 8 || (skip && !strcmp(name, skip))) continue;
            strlcpy(rec, REC, sizeof rec); strlcpy(rec + sizeof REC - 1, name, sizeof rec - sizeof REC + 1);
            char *m = slurp(rec);
            for (char *l = m; l && *l && !found; l = strchr(l, '\n') ? strchr(l, '\n') + 1 : l + strlen(l)) {
                char *e = strchr(l, '\n') ? strchr(l, '\n') : l + strlen(l);
                found = (e - l > (long)pl && e[-pl - 1] == ' ' && !memcmp(e - pl, path, pl) &&
                         (!memcmp(l, "file ", 5) || !memcmp(l, "link ", 5)));
            }
            free(m);
        }
    fs_close(h);
    return found;
}

/* Undo a record's lines, last first: its files and links (unless another
 * package has them too), then the directories it made, if empty. */
static void undo(char *m, const char *name)
{
    static char *lines[4096];
    int n = 0;
    for (char *l = m; *l && n < 4096; ) {
        lines[n++] = l;
        char *e = strchr(l, '\n');
        if (!e) break;
        *e = 0; l = e + 1;
    }
    while (n--) {
        char *p = lines[n], *k = word(&p), *path = p;
        while (*path && strchr(path, ' ')) path = strchr(path, ' ') + 1;   /* (the last word) */
        if (!strcmp(k, "dir")) fs_rmdir(path);
        else if ((!strcmp(k, "file") || !strcmp(k, "link")) && !owned(path, name)) fs_unlink(path);
    }
}

static int remove(const char *name, int quiet)
{
    char rec[300];
    strlcpy(rec, REC, sizeof rec); strlcpy(rec + sizeof REC - 1, name, sizeof rec - sizeof REC + 1);
    char *m = strchr(name, '/') ? 0 : slurp(rec);
    if (!m) { if (!quiet) say("pkg: %s is not installed\n", name); return 1; }
    undo(m, name);
    free(m);
    fs_unlink(rec);
    if (!quiet) say("pkg: %s removed\n", name);
    return 0;
}

static int says(const char *m, const char *key, const char *val)   /* has it the line "key val"? */
{
    char want[300];
    size_t n = strlcpy(want, key, sizeof want);
    want[n++] = ' ';
    n += strlcpy(want + n, val, sizeof want - n);
    for (const char *l = m, *e; (e = strchr(l, '\n')); l = e + 1)
        if ((size_t)(e - l) == n && !memcmp(l, want, n)) return 1;
    return 0;
}

/* name (its record: rec) is installed: the packages it replaces go, and those
 * that replaced it (model over model-large: the small one is wanted again). */
static void replace(const char *rec, const char *name)
{
    static char buf[4096];
    char o[256], path[300];
    int again = 1;
    while (again) {                                 /* (the folder read anew after each one removed) */
        long h = fs_open(REC, FS_RDONLY | FS_DIRECTORY, 0), n;
        uint64_t cs = 0, ino;
        int type;
        again = 0;
        while (h >= 0 && !again && (n = fs_readdir(h, &cs, buf, sizeof buf)) > 0)
            for (const char *p = buf; !again && fs_dirent(&p, buf + n, &ino, &type, o); ) {
                if (type != 8 || !strcmp(o, name)) continue;
                strlcpy(path, REC, sizeof path); strlcpy(path + sizeof REC - 1, o, sizeof path - sizeof REC + 1);
                char *m = slurp(path);
                again = m && (says(rec, "replaces", o) || says(m, "replaces", name)) && !remove(o, 1);
                free(m);
            }
        if (h >= 0) fs_close(h);
        if (again) say("pkg: %s removed: %s replaces it\n", o, name);
    }
}

/* The assistant, if it runs, has the model it started with: started again
 * (conversations are on the disk), it takes the one there is now. */
static void new_model(const char *rec)
{
    static svc_info_t s[SVC_MAX];
    static long init;
    const char *l = rec;
    while (*l && memcmp(l, " /models/", 9)) l++;
    if (!*l) return;
    msg_t m = { .w = { INIT_LIST }, .rbuf = s, .rlen = sizeof s };
    long n = call_named(&init, "init", &m, 0) < 0 ? 0 : (long)m.w[0];
    for (long i = 0; i < n; i++)
        if (!strcmp(s[i].name, "sia") && s[i].state == SVC_RUNNING) {
            msg_t r = { .w = { INIT_RESTART }, .sbuf = "sia", .slen = 4 };
            call_named(&init, "init", &r, 0);
        }
}

/* One file's data: its pieces, inflated, hashed and written -> 0, BADSHA or -error */
enum { BADSHA = 1 };
static long put_file(const char *path, int mode, uint64_t size, const char *sha)
{
    static uint8_t *z, *p;
    if (!z && (!(z = malloc(ZBOUND(PIECE))) || !(p = malloc(PIECE)))) return -ENOMEM;
    fs_unlink(path);                                /* (a link, or a file another package has: replaced) */
    long h = fs_open(path, FS_WRONLY | FS_CREAT | FS_TRUNC, mode), e = 0;
    if (h < 0) return h;
    sha_t s;
    sha_init(&s, SHA256);
    for (uint64_t off = 0; off < size && !e; ) {
        uint32_t hd;
        size_t want = size - off < PIECE ? (size_t)(size - off) : PIECE, n = 0;
        if (get(&hd, 4) || (hd & 0x7fffffff) > ZBOUND(PIECE) || get(z, hd & 0x7fffffff)) { e = -EIO; break; }
        if (hd >> 31) { memcpy(p, z, hd & 0x7fffffff); n = hd & 0x7fffffff; }
        else { size_t used; long r = zinflate(z, hd, p, PIECE, &used); n = r < 0 ? 0 : (size_t)r; }
        if (n != want) { e = -EIO; break; }
        sha_update(&s, p, n);
        for (size_t w = 0; w < n && !e; w += FS_MAX)
            if ((e = fs_write(h, off + w, p + w, n - w < FS_MAX ? n - w : FS_MAX)) > 0) e = 0;
        off += n;
        progress(n);
    }
    fs_close(h);
    char hex[65];
    hexsha(&s, hex);
    if (!e && strcmp(hex, sha)) e = BADSHA;
    if (!e) fs_chmod(path, mode);
    return e;
}

/* The rest of the package read: is its SHA-256 the index's? */
static int whole(const char *sha)
{
    char hex[65];
    long r;
    while ((r = more()) > 0) ;
    hexsha(&psha, hex);
    return !r && !strcmp(hex, sha);
}

/* Install the open package; sha: the whole file's, from the index (or 0) */
static int install_open(const char *src, const char *sha)
{
    /* the manifest: lines up to "end" */
    static char man[MAXMAN + 1], rec[MAXMAN + 1], name[64], ver[32], tmp[MAXMAN + 1];
    size_t n = 0, rn = 0, ln = 0;
    while (n < MAXMAN && !get(man + n, 1))
        if (man[n++] == '\n') {
            if (n - ln == 4 && !memcmp(man + ln, "end\n", 4)) break;
            ln = n;
        }
    if (n < 16 || memcmp(man, "SIEOS-PKG 1\n", 12) || memcmp(man + n - 4, "end\n", 4)) { say("pkg: %s: not a SIEOS package\n", src); return 1; }
    man[n - 4] = 0;
    field(man, "name", name, sizeof name);
    field(man, "version", ver, sizeof ver);
    if (!name[0] || strchr(name, '/')) { say("pkg: %s: no name\n", src); return 1; }
    /* what it would overwrite: only its own older files, or another package's */
    strlcpy(tmp, man, sizeof tmp);
    for (char *l = tmp, *e; *l; l = e + 1) {
        if (!(e = strchr(l, '\n'))) e = l + strlen(l) - 1;
        else *e = 0;
        char *p = l, *k = word(&p), *path = p;
        while (*path && strchr(path, ' ')) path = strchr(path, ' ') + 1;
        siefs_stat_t st;
        if ((!strcmp(k, "file") || !strcmp(k, "link")) && !fs_stat(path, &st, 1) && !owned(path, 0)) {
            say("pkg: %s: %s is already there (not from a package): nothing installed\n", name, path);
            return 1;
        }
    }
    if (!remove(name, 1)) say("pkg: %s: the version installed removed first\n", name);
    fs_mkdir("/etc/pkg", 0755);
    /* its lines, in order; the record grows as they are done */
    total(strnum(field(man, "size", tmp, sizeof tmp)));
    long err = 0;
    uint64_t files = 0, bytes = 0;
    for (char *l = man, *e; *l && !err; l = e + 1) {
        if (!(e = strchr(l, '\n'))) e = l + strlen(l) - 1;
        else *e = 0;
        char line[600], *p = line, *k;
        strlcpy(line, l, sizeof line);
        k = word(&p);
        siefs_stat_t st;
        int keep = 1;
        if (!strcmp(k, "dir")) {
            keep = fs_stat(p, &st, 0) < 0;
            if (keep && (err = fs_mkdir(p, 0755)) < 0) say("pkg: %s: cannot make it\n", p);
        } else if (!strcmp(k, "file")) {
            char *m = word(&p), *sz = word(&p), *sha = word(&p);
            int mode = 0;
            for (; *m >= '0' && *m <= '7'; m++) mode = mode * 8 + *m - '0';
            long size = strnum(sz);
            if ((err = size < 0 ? -EINVAL : put_file(p, mode, (uint64_t)size, sha)))
                say("pkg: %s: %s\n", p, err == BADSHA ? "bad SHA-256 (a damaged package)" : err == -EIO ? "the package is cut short or damaged" : "cannot write it");
            files++; bytes += (uint64_t)(size > 0 ? size : 0);
        } else if (!strcmp(k, "link")) {
            char *target = word(&p);
            fs_unlink(p);
            if ((err = fs_symlink(target, p)) < 0) say("pkg: %s: cannot make the link\n", p);
        }
        if (keep) { rn += strlcpy(rec + rn, l, sizeof rec - rn - 1); rec[rn++] = '\n'; rec[rn] = 0; }
    }
    if (!err && sha && !whole(sha)) { err = BADSHA; say("pkg: %s: not the package the repository's index names (bad SHA-256)\n", name); }
    if (err) { undo(rec, name); say("pkg: %s not installed\n", name); return 1; }
    char path[300];
    strlcpy(path, REC, sizeof path); strlcpy(path + sizeof REC - 1, name, sizeof path - sizeof REC + 1);
    long h = fs_open(path, FS_WRONLY | FS_CREAT | FS_TRUNC, 0644);
    if (h < 0 || fs_write(h, 0, rec, rn) != (long)rn || fs_write(h, rn, "end\n", 4) != 4) {
        say("pkg: %s: cannot record it\n", path);
        if (h >= 0) fs_close(h);
        undo(rec, name);
        return 1;
    }
    fs_close(h);
    replace(rec, name);
    new_model(rec);
    say("pkg: %s %s installed: %lu files, %lu KiB\n", name, ver, files, bytes >> 10);
    return 0;
}

static int install(const char *src, const char *sha)
{
    if (src_open(src)) return 1;
    int r = install_open(src, sha);
    src_close();
    return r;
}

/* ---- the repository: its index, "pkg NAME VERSION SIZE FILESIZE SHA256 FILE SUMMARY" lines */
typedef struct { char *name, *ver, *size, *fsize, *sha, *file, *sum; } entry_t;
static entry_t ent[512];
static int nent;
static char repo[256];

static int repo_load(void)                          /* -> 0, or 1 (said why) */
{
    static char idx[4 * MAXMAN + 1];
    char url[400];
    char *c = slurp(CONF);
    if (!c || !field(c, "repo", repo, sizeof repo)[0]) strlcpy(repo, REPO, sizeof repo);
    free(c);
    size_t n = strlen(repo);
    while (n && repo[n - 1] == '/') repo[--n] = 0;
    strlcpy(url, repo, sizeof url); strlcpy(url + n, "/" ARCH "/packages.txt", sizeof url - n);
    if (src_open(url)) return 1;
    long r;
    for (n = 0; (r = more()) > 0 && n + (size_t)r < sizeof idx; n += (size_t)r) memcpy(idx + n, rb, (size_t)r);
    src_close();
    idx[n] = 0;
    if (r || memcmp(idx, "SIEOS-REPO 1\n", 13) || n < 17 || memcmp(idx + n - 4, "end\n", 4)) {
        say("pkg: %s: not a repository's index, or cut short\n", url);
        return 1;
    }
    nent = 0;
    for (char *l = idx, *e; (e = strchr(l, '\n')) && nent < (int)(sizeof ent / sizeof *ent); l = e + 1) {
        *e = 0;
        char *p = l;
        if (strcmp(word(&p), "pkg")) continue;
        entry_t *t = &ent[nent];
        t->name = word(&p); t->ver = word(&p); t->size = word(&p); t->fsize = word(&p); t->sha = word(&p); t->file = word(&p); t->sum = p;
        if (t->name[0] && strlen(t->sha) == 64 && t->file[0] && !strchr(t->name, '/') && !strchr(t->file, '/')) nent++;
    }
    return 0;
}

static int vercmp(const char *a, const char *b)     /* by their numbers, in order: 20261018 < 20261218 < 20261218.1 */
{
    while (*a || *b) {
        uint64_t x = 0, y = 0;
        while (*a && (*a < '0' || *a > '9')) a++;
        while (*b && (*b < '0' || *b > '9')) b++;
        for (; *a >= '0' && *a <= '9'; a++) x = x * 10 + (uint64_t)(*a - '0');
        for (; *b >= '0' && *b <= '9'; b++) y = y * 10 + (uint64_t)(*b - '0');
        if (x != y) return x < y ? -1 : 1;
    }
    return 0;
}

static int installed(const char *name, char *ver, size_t n)   /* -> 1 and its version, or 0 */
{
    char rec[300];
    strlcpy(rec, REC, sizeof rec); strlcpy(rec + sizeof REC - 1, name, sizeof rec - sizeof REC + 1);
    char *m = strchr(name, '/') ? 0 : slurp(rec);
    ver[0] = 0;
    if (!m) return 0;
    field(m, "version", ver, n);
    free(m);
    return 1;
}

/* A package of the index. A first install reads it as it arrives; over an
 * older version it is downloaded and checked whole first, so a connection
 * that fails leaves the old version working. */
static int fetch(const entry_t *t, int have)
{
    char url[600];
    size_t n = strlcpy(url, repo, sizeof url);
    n += strlcpy(url + n, "/" ARCH "/", sizeof url - n);
    strlcpy(url + n, t->file, sizeof url - n);
    phase(0, have ? 800 : 1000);
    if (!have) return install(url, t->sha);
    if (src_open(url)) return 1;
    fs_unlink(NEWPKG);
    long h = fs_open(NEWPKG, FS_WRONLY | FS_CREAT | FS_TRUNC, 0600), r = 0, w = h;
    uint64_t off = 0;
    total(strnum(t->fsize));
    while (w >= 0 && (r = more()) > 0) {
        progress((uint64_t)r);
        for (size_t o = 0; o < rlen && w >= 0; o += (size_t)w, off += (uint64_t)w)
            if (!(w = fs_write(h, off, rb + o, rlen - o < FS_MAX ? rlen - o : FS_MAX))) w = -EIO;
    }
    if (h >= 0) fs_close(h);
    int bad = 1;
    if (w < 0) say("pkg: %s: cannot write it\n", NEWPKG);
    else if (r < 0 || !whole(t->sha)) say("pkg: %s: cut short, or not the package the index names (bad SHA-256)\n", url);
    else bad = 0;
    src_close();
    if (bad) say("pkg: %s: the version installed is kept\n", t->name);
    else { phase(800, 200); bad = install(NEWPKG, 0); }
    fs_unlink(NEWPKG);
    return bad;
}

static int from_repo(const char *name)
{
    char ver[32];
    if (repo_load()) return 1;
    for (int i = 0; i < nent; i++)
        if (!strcmp(ent[i].name, name)) {
            int have = installed(name, ver, sizeof ver);
            if (have && vercmp(ver, ent[i].ver) >= 0) { say("pkg: %s %s is already installed, the newest\n", name, ver); return 0; }
            return fetch(&ent[i], have);
        }
    say("pkg: %s: not in the repository %s (pkg search lists it; a file: ./%s)\n", name, repo, name);
    return 1;
}

static int upgrade(const char *name)                /* (0: all) */
{
    char ver[32];
    int bad = 0, done = 0, seen = 0;
    if (name && !installed(name, ver, sizeof ver)) { say("pkg: %s is not installed\n", name); return 1; }
    if (repo_load()) return 1;
    for (int i = 0; i < nent; i++) {
        if ((name && strcmp(ent[i].name, name)) || !installed(ent[i].name, ver, sizeof ver)) continue;
        seen = 1;
        if (vercmp(ver, ent[i].ver) >= 0) continue;
        say("pkg: %s %s -> %s\n", ent[i].name, ver, ent[i].ver);
        if (fetch(&ent[i], 1)) bad = 1; else done++;
    }
    if (name && !seen) { say("pkg: %s: not in the repository %s\n", name, repo); return 1; }
    if (!bad && !done) say("pkg: nothing to upgrade\n");
    return bad;
}

static int has(const char *s, const char *w)        /* w in s, whatever the case */
{
    for (; *s; s++) {
        size_t i = 0;
        while (w[i] && s[i] && (s[i] | 32) == (w[i] | 32)) i++;
        if (!w[i]) return 1;
    }
    return !*w;
}

static int search(const char *w)
{
    char ver[32];
    int any = 0;
    if (repo_load()) return 1;
    for (int i = 0; i < nent; i++) {
        entry_t *t = &ent[i];
        if (!has(t->name, w) && !has(t->sum, w)) continue;
        int have = installed(t->name, ver, sizeof ver);
        long k = strnum(t->fsize);
        say("%-14s %-12s %8ld KiB  %s%s\n", t->name, t->ver, k > 0 ? (k + 1023) >> 10 : 0, t->sum,
               !have ? "" : vercmp(ver, t->ver) < 0 ? " [older one installed]" : " [installed]");
        any = 1;
    }
    if (!any) say("pkg: nothing found in %s\n", repo);
    return !any;
}

static int list(void)
{
    long h = fs_open(REC, FS_RDONLY | FS_DIRECTORY, 0);
    static char buf[4096];
    char name[256], path[300], ver[32], size[24];
    uint64_t cs = 0, ino;
    int type, any = 0;
    long n;
    while (h >= 0 && (n = fs_readdir(h, &cs, buf, sizeof buf)) > 0)
        for (const char *p = buf; fs_dirent(&p, buf + n, &ino, &type, name); ) {
            if (type != 8) continue;
            strlcpy(path, REC, sizeof path); strlcpy(path + sizeof REC - 1, name, sizeof path - sizeof REC + 1);
            char *m = slurp(path);
            if (!m) continue;
            long s = strnum(field(m, "size", size, sizeof size));
            say("%-14s %-12s %8ld KiB\n", name, field(m, "version", ver, sizeof ver), s > 0 ? s >> 10 : 0);
            free(m);
            any = 1;
        }
    if (h >= 0) fs_close(h);
    if (!any) say("no packages installed (the base system only)\n");
    return 0;
}

int main(int argc, char **argv)
{
    mk_ident_t me;
    sys_ident(0, &me);
    if (argc > 1 && !strcmp(argv[1], "-p")) { show = 1; argc--; argv++; }
    if (argc == 2 && !strcmp(argv[1], "list")) return list();
    if ((argc == 2 || argc == 3) && !strcmp(argv[1], "search")) return search(argc == 3 ? argv[2] : "");
    int up = (argc == 2 || argc == 3) && !strcmp(argv[1], "upgrade");
    if (!up && (argc != 3 || (strcmp(argv[1], "install") && strcmp(argv[1], "remove")))) {
        say("usage: pkg search [WORD], pkg install NAME|FILE|URL, pkg upgrade [NAME],\n       pkg remove NAME, pkg list\n");
        return 2;
    }
    if (me.uid) { say("pkg: only root installs and removes packages\n"); return 1; }
    if (up) return upgrade(argc == 3 ? argv[2] : 0);
    if (argv[1][0] == 'r') return remove(argv[2], 0);
    size_t n = strlen(argv[2]);                     /* (a path or a URL has a /, a file ends in .pkg; else a name) */
    return strchr(argv[2], '/') || (n > 4 && !strcmp(argv[2] + n - 4, ".pkg")) ? install(argv[2], 0) : from_repo(argv[2]);
}
