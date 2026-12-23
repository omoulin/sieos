/*
 * files.c - The Files window (docs/desktop.md, docs/files.md): the folders
 * of this computer and of other ones (Windows / Samba shares, FTP servers),
 * and what can be done with what is in them.
 *
 *   ┌ [Up] / > home > alice                                  [Snapshots] ┐
 *   │ [New folder] [Rename] [Copy] [Cut] [Paste] [Delete]  [Hidden] [Connect]
 *   │ PLACES      │ NAME              MODIFIED          KIND       SIZE   │
 *   │  Home       │ ▸ docs            2026-12-01 10:02  folder        -   │
 *   │  Downloads  │   report.txt      2026-12-20 18:40  text       12 KB  │
 *   │ NETWORK     │                                                       │
 *   │  work (FTP) │                                                       │
 *   │  + Connect  │ 2 items, 1 selected (12 KB)              [Stop]       │
 *
 * A click chooses a row (Ctrl+click: one more or one less; Shift+click:
 * all from the last one); a double-click (or Enter) opens it: a folder in
 * place, a file in the editor, a launcher (.app) starts; a file of another
 * computer is first copied into ~/Downloads. A right click: the menu of
 * what can be done. Keys: arrows (Shift: more), Ctrl+A all, Ctrl+C / X / V
 * copy, cut, paste (between any two places), Delete, F2 rename, Ctrl+N a
 * new folder, F5 again, Backspace up, letters: only the names with them
 * (Esc: all again). A column's title sorts by it (again: the other way).
 *
 * The desktop runs as root, so what changes files is done by /bin/files
 * (docs/files.md) run as the logged-in user: two of them on the consoles
 * "atlas#FILES_CHAN" (listings of other computers, places, passwords) and
 * FILES_CHAN + 1 (copies, moves, removals: its progress drawn; Stop sends
 * it SIGINT). This computer's folders are read here (what the user may
 * read). A server that asks for a password: the window asks, and gives
 * it to both (kept until the window closes; Remember: in ~/.files).
 * Snapshots opens the hidden .snapshots folder of the volume this folder
 * is in (docs/siefs.md): old versions of everything, read only.
 *
 * Part of SIEOS. (c) Olivier Moulin. SPDX-License-Identifier: GPL-3.0-only
 */
#include "atlas.h"
#include "mk/crypto.h"                  /* wipe */

#define TOP 48                           /* the insides start this far below their top */
#define ROW 34
#define HEAD 30                          /* the columns' header */
#define BAR 50                           /* a row of buttons */
#define STATH 44                         /* the status line, at the bottom */
#define SIDEW 190                        /* the places, at the left, when there is room */
#define KINDW 110
#define SIZEW 100
#define DATEW 190
#define PL 600                           /* a place: a path, or a URL */
#define CMDMAX 3800                      /* the longest command for /bin/files (it takes 4095) */

typedef struct { char name[256]; uint8_t dir, sel; uint64_t size; int64_t mtime; } fent_t;
static fent_t *ent, *rent;               /* the entries; those of a listing coming in */
static int nent, cap, nrent, rcap;
static int *vis, nvis, vcap;             /* the rows shown: the entries' indexes, in order */
static int cur = -1, anchor = -1, scroll, sortc, sortd, hidden;
static char cwd[PL], filter[64], status[200];
static int status_err, loading, load_err;
static uint64_t last_t;                  /* (a double click: the same row twice within 450 ms) */
static int last_row = -1;

/* What a form asks for: a name (rename, a new folder), a server, a password, yes or no. */
enum { FM_NONE, FM_RENAME, FM_MKDIR, FM_CONNECT, FM_PASS, FM_DELETE, FM_REPLACE };
enum { FV_SERVER, FV_PATH, FV_USER, FV_PASS, FV_N };
static int form, ffield, fsmb = 1, fremember;
static char fv[FV_N][256], ftarget[PL];  /* the fields; what the form is about */

/* The clipboard of files: places, one a line; cut: moved when pasted. */
static char *fclip;
static int nclip, clip_cut;

static struct { char name[64], place[PL]; int saved; } pl[24];
static int npl;

/* ---- Places: this computer's paths, and URLs. */
static int remote(const char *p) { return !memcmp(p, "smb://", 6) || !memcmp(p, "ftp://", 6); }
static int root_len(const char *p)       /* "/" or "smb://user@host/": the part Up stops at */
{
    if (!remote(p)) return 1;
    const char *s = strchr(p + 6, '/');
    return s ? (int)(s - p) + 1 : (int)strlen(p);
}
static void join(char *out, size_t cap_, const char *dir, const char *name)
{
    size_t k = strlcpy(out, dir, cap_);
    if (k && out[k - 1] != '/' && k + 1 < cap_) out[k++] = '/';
    strlcpy(out + k, name, cap_ - k);
}
static void path_of(int i, char *out, size_t cap_) { join(out, cap_, cwd, ent[i].name); }
static void parent_of(const char *p, char *out, size_t cap_)
{
    strlcpy(out, p, cap_);
    size_t n = strlen(out), r = (size_t)root_len(out);
    while (n > r && out[n - 1] == '/') out[--n] = 0;
    while (n > r && out[n - 1] != '/') out[--n] = 0;
    while (n > r && out[n - 1] == '/') out[--n] = 0;
}
static char *strstr_snap(char *p)        /* where "/.snapshots" starts in a path, or 0 */
{
    for (; *p; p++) if (!memcmp(p, "/.snapshots", 11) && (p[11] == '/' || !p[11])) return p;
    return 0;
}
static void set_status(const char *s, int err) { strlcpy(status, s, sizeof status); status_err = err; }
static int lower(int c) { return c >= 'A' && c <= 'Z' ? c + 32 : c; }
static int has_ci(const char *s, const char *w)   /* w in s, any case */
{
    size_t n = strlen(w);
    for (; *s; s++) { size_t i = 0; while (i < n && lower((uint8_t)s[i]) == lower((uint8_t)w[i])) i++; if (i == n) return 1; }
    return !n;
}
static int cmp_ci(const char *a, const char *b)
{
    for (; *a && lower((uint8_t)*a) == lower((uint8_t)*b); a++, b++) ;
    return lower((uint8_t)*a) - lower((uint8_t)*b);
}

/* What a file is, by its name. */
static const char *kind_of(const fent_t *e)
{
    if (e->dir) return "folder";
    const char *x = 0;
    for (const char *p = e->name; *p; p++) if (*p == '.') x = p + 1;
    if (!x || x == e->name + 1) return "file";
    static const struct { const char *ext, *kind; } k[] = {
        { "app", "app" }, { "c", "C source" }, { "h", "C header" }, { "py", "Python" }, { "sh", "shell" },
        { "txt", "text" }, { "md", "Markdown" }, { "conf", "settings" }, { "json", "JSON" }, { "gguf", "model" },
        { "mp3", "music" }, { "wav", "sound" }, { "ppm", "picture" }, { "png", "picture" }, { "jpg", "picture" },
        { "pdf", "PDF" }, { "zip", "archive" }, { "pkg", "package" }, { "html", "web page" },
    };
    for (size_t i = 0; i < sizeof k / sizeof *k; i++) if (!cmp_ci(x, k[i].ext)) return k[i].kind;
    return "file";
}
static void fmt_size(char *o, uint64_t s)
{
    static const char *u[] = { " B", " KB", " MB", " GB", " TB" };
    int k = 0;
    uint64_t t = 0;
    while (s >= 1024 * 10 && k < 4) { t = s % 1024; s /= 1024; k++; }
    if (s >= 1024 && k < 4) { t = s % 1024; s /= 1024; k++; }
    char *p = o + num(o, (long)s);
    if (k && s < 10) { *p++ = '.'; *p++ = (char)('0' + t * 10 / 1024); }
    strlcpy(p, u[k], 4);
}

/* ---- The rows shown: the entries (hidden ones or not, filtered), sorted. */
static int before(const fent_t *a, const fent_t *b)
{
    if (a->dir != b->dir) return a->dir;
    long d = 0;
    if (sortc == 1) d = a->mtime < b->mtime ? -1 : a->mtime > b->mtime;
    else if (sortc == 2) d = cmp_ci(kind_of(a), kind_of(b));
    else if (sortc == 3) d = a->size < b->size ? -1 : a->size > b->size;
    if (!d) d = cmp_ci(a->name, b->name);
    if (!d) d = strcmp(a->name, b->name);
    return sortd ? d > 0 : d < 0;
}
static void relist(void)
{
    int keep = cur >= 0 && cur < nvis ? vis[cur] : -1;
    if (vcap < nent + 1) { int *v = realloc(vis, (size_t)(nent + 64) * sizeof *v); if (!v) return; vis = v; vcap = nent + 64; }
    nvis = 0;
    for (int i = 0; i < nent; i++) {
        if (!hidden && ent[i].name[0] == '.') { ent[i].sel = 0; continue; }
        if (filter[0] && !has_ci(ent[i].name, filter)) { ent[i].sel = 0; continue; }
        vis[nvis++] = i;
    }
    for (int gap = nvis / 2; gap > 0; gap /= 2)                  /* (Shell's sort) */
        for (int i = gap; i < nvis; i++)
            for (int j = i; j >= gap && before(&ent[vis[j]], &ent[vis[j - gap]]); j -= gap) { int t = vis[j]; vis[j] = vis[j - gap]; vis[j - gap] = t; }
    cur = -1;
    for (int i = 0; i < nvis; i++) if (vis[i] == keep) cur = i;
}
static int nsel(uint64_t *bytes)
{
    int n = 0;
    if (bytes) *bytes = 0;
    for (int i = 0; i < nvis; i++) if (ent[vis[i]].sel) { n++; if (bytes) *bytes += ent[vis[i]].size; }
    return n;
}
static void sel_none(void) { for (int i = 0; i < nent; i++) ent[i].sel = 0; }
static int add_ent(fent_t **v, int *n, int *c, const char *name, int dir, uint64_t size, int64_t mtime)
{
    if (*n == *c) { int k = *c ? 2 * *c : 128; fent_t *e = realloc(*v, (size_t)k * sizeof *e); if (!e) return -1; *v = e; *c = k; }
    fent_t *e = &(*v)[(*n)++];
    strlcpy(e->name, name, sizeof e->name);
    e->dir = (uint8_t)dir; e->sel = 0; e->size = size; e->mtime = mtime;
    return 0;
}

/* ---- /bin/files -S, as the user: one for listings and such, one for what changes files. */
enum { K_LS, K_PLACES, K_SAVE, K_PASS, K_OP, K_FETCH };
typedef struct {
    int pid, chan, busy, nq, ok;
    long reader;
    size_t want, ll;
    char *q[24];
    int kind[24];
    char line[1200];
} helper_t;
static helper_t hl, ho;                  /* (their channels: FILES_CHAN, + 1) */
static char op_err[200], fetched[PL], asked[PL];   /* the last error of an operation; a file to open when copied; asking for */
static char ask_cmd[4096];               /* the command that needed the password: again once it is given, */
static helper_t *ask_h;                  /* by that helper */
static int ask_kind;
static uint64_t pdone, ptotal;
static char pname[64];
static void load(void);

static int start(helper_t *h)
{
    acct_user_t u;
    if (h->pid > 0) return 0;
    h->chan = h == &hl ? FILES_CHAN : FILES_CHAN + 1;
    if (acct_user(0, atlas_uid(), &u)) return -1;
    mk_spawn_t o = { .flags = SPAWN_CONSOLE };
    char *c = o.console + strlcpy(o.console, "atlas#", sizeof o.console);
    c[num(c, h->chan)] = 0;
    long p = spawn_file("/bin/files", "files -S", u.uid, u.gid, &o);
    if (p < 0) { set_status("Cannot start /bin/files.", 1); return -1; }
    h->pid = (int)p; h->reader = 0; h->busy = 0; h->ll = 0;
    say("atlas: files: helper %d started (pid %d)\n", h->chan - FILES_CHAN, h->pid);
    return 0;
}
static void pump(helper_t *h)
{
    if (!h->nq || h->busy || start(h) < 0 || !h->reader) return;
    size_t n = strlen(h->q[0]);
    char *line = h->q[0];
    line[n] = '\n';                                    /* (the 0 after it stays: see ask) */
    if (n + 1 > h->want) n = h->want - 1;
    msg_t m = { .w = { n + 1 }, .sbuf = line, .slen = n + 1 };
    ipc_reply(h->reader, &m);
    line[n] = 0;
    h->reader = 0; h->busy = 1; h->ok = 0; h->ll = 0;
    if (h->kind[0] == K_PLACES) { int k = 0; while (k < npl && !pl[k].saved) k++; npl = k; }   /* (the saved ones: read again) */
    if (h == &ho) { op_err[0] = 0; pdone = ptotal = 0; pname[0] = 0; }
}
/* A command: words joined by tabs (w[0] the command), queued. */
static int hrun(helper_t *h, int kind, const char *const *w, int n)
{
    if (h->nq == 24) { set_status("Too much to do at once.", 1); return -1; }
    size_t len = 0;
    for (int i = 0; i < n; i++) len += strlen(w[i]) + 1;
    char *s = malloc(len + 2);
    if (!s) return -1;
    size_t k = 0;
    for (int i = 0; i < n; i++) { if (i) s[k++] = '\t'; k += strlcpy(s + k, w[i], len + 2 - k); }
    s[k] = 0;
    h->q[h->nq] = s; h->kind[h->nq++] = kind;
    pump(h);
    return 0;
}
static void run1(helper_t *h, int kind, const char *a, const char *b, const char *c)
{
    const char *w[3] = { a, b, c };
    hrun(h, kind, w, c ? 3 : b ? 2 : 1);
}
static int busy_op(void) { return ho.nq > 0; }

/* "smb://dom;user@host:port/..." -> host, user (the %XX undone, as /bin/files does) */
static void unesc(char *d, size_t cap_, const char *s, size_t n)
{
    size_t k = 0;
    for (size_t i = 0; i < n && k + 1 < cap_; i++) {
        int a = i + 2 < n + 1 && s[i] == '%' ? s[i + 1] : 0, b = a ? s[i + 2] : 0;
        int ha = a >= '0' && a <= '9' ? a - '0' : (a | 32) >= 'a' && (a | 32) <= 'f' ? (a | 32) - 'a' + 10 : -1;
        int hb = b >= '0' && b <= '9' ? b - '0' : (b | 32) >= 'a' && (b | 32) <= 'f' ? (b | 32) - 'a' + 10 : -1;
        if (s[i] == '%' && i + 2 < n && ha >= 0 && hb >= 0) { d[k++] = (char)(ha << 4 | hb); i += 2; }
        else d[k++] = s[i];
    }
    d[k] = 0;
}
static void who(const char *url, char *host, char *user)
{
    const char *a = url + 6, *e = strchr(a, '/'), *at = 0, *h = a;
    if (!e) e = a + strlen(a);
    for (const char *p = a; p < e; p++) if (*p == '@') at = p;
    user[0] = 0;
    if (at) {
        const char *u = a, *c = 0;
        for (const char *p = a; p < at; p++) { if (*p == ';') u = p + 1; if (*p == ':' && !c && p >= u) c = p; }
        unesc(user, 64, u, (size_t)((c ? c : at) - u));
        h = at + 1;
    }
    const char *pc = h;
    while (pc < e && *pc != ':') pc++;
    unesc(host, 128, h, (size_t)(pc - h));
}

static void answered(helper_t *h)        /* a command's last line came */
{
    int kind = h->kind[0];
    free(h->q[0]);
    memmove(h->q, h->q + 1, (size_t)(h->nq - 1) * sizeof *h->q);
    memmove(h->kind, h->kind + 1, (size_t)(h->nq - 1) * sizeof *h->kind);
    h->nq--; h->busy = 0;
    if (kind == K_LS) {
        loading = 0;
        if (h->ok) {
            fent_t *t = ent; int c = cap;
            ent = rent; nent = nrent; cap = rcap;
            rent = t; rcap = c; nrent = 0;
            load_err = 0; cur = anchor = -1; scroll = 0;
            relist();
            say("atlas: files %s: %d entries\n", cwd, nvis);
        } else load_err = 1;
    } else if (kind == K_SAVE) run1(&hl, K_PLACES, "places", 0, 0);
    else if (kind == K_OP || kind == K_FETCH) {
        if (h->ok && !op_err[0]) {
            set_status(kind == K_FETCH ? "Copied into Downloads." : "Done.", 0);
            if (!h->nq) say("atlas: files: done\n");
            if (kind == K_FETCH && fetched[0]) { char p[PL]; strlcpy(p, fetched, sizeof p); fetched[0] = 0; atlas_open_file(p); }
        } else {
            set_status(op_err[0] ? op_err : "Stopped.", 1);
            say("atlas: files: failed: %s\n", status);
        }
        if (!h->nq) { if (clip_cut && h->ok) { free(fclip); fclip = 0; nclip = clip_cut = 0; } load(); }
    }
    pump(h);
}
static void line_in(helper_t *h, char *l)
{
    int kind = h->kind[0];
    if (!strcmp(l, "ok")) { h->ok = 1; return; }
    if (!memcmp(l, "error: ", 7)) {
        const char *m = l + 7;
        if (kind == K_LS) { set_status(m, 1); say("atlas: files: %s\n", l); }
        else if (h == &ho && !op_err[0]) strlcpy(op_err, m, sizeof op_err);
        return;
    }
    if (!memcmp(l, "ask\tpass\t", 9)) {                 /* a password: asked, then the command again */
        if (form == FM_NONE || form == FM_PASS) {
            strlcpy(asked, l + 9, sizeof asked);
            form = FM_PASS; ffield = FV_PASS; fv[FV_PASS][0] = 0; fremember = 0;
            say("atlas: files: password asked for %s\n", asked);
            strlcpy(ask_cmd, h->q[0], sizeof ask_cmd);
            ask_h = h; ask_kind = kind;
        }
        return;
    }
    if (!memcmp(l, "progress\t", 9)) {
        char *p = l + 9, *t = strchr(p, '\t'), *n = t ? strchr(t + 1, '\t') : 0;
        if (!n) return;
        *t = *n = 0;
        pdone = (uint64_t)strnum(p); ptotal = (uint64_t)strnum(t + 1);
        strlcpy(pname, n + 1, sizeof pname);
        return;
    }
    if (kind == K_LS && (l[0] == 'd' || l[0] == 'f') && l[1] == '\t') {   /* d|f SIZE TIME NAME */
        char *s = l + 2, *t = strchr(s, '\t'), *n = t ? strchr(t + 1, '\t') : 0;
        if (!n) return;
        *t = *n = 0;
        add_ent(&rent, &nrent, &rcap, n + 1, l[0] == 'd', (uint64_t)strnum(s), strnum(t + 1));
        return;
    }
    if (kind == K_PLACES) {                              /* NAME PLACE [saved] */
        char *t = strchr(l, '\t'), *e = t ? strchr(t + 1, '\t') : 0;
        if (!t || npl >= (int)(sizeof pl / sizeof *pl)) return;
        *t = 0;
        if (e) *e = 0;
        strlcpy(pl[npl].name, l, sizeof pl[0].name);
        strlcpy(pl[npl].place, t + 1, sizeof pl[0].place);
        pl[npl++].saved = 1;
    }
}
static int bytes_in(helper_t *h, const char *d, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        if (d[i] != '\n') { if (h->ll + 1 < sizeof h->line) h->line[h->ll++] = d[i]; continue; }
        h->line[h->ll] = 0;
        h->ll = 0;
        if (!h->busy) continue;
        if (!strcmp(h->line, "\x1e")) answered(h);
        else line_in(h, h->line);
    }
    return 1;
}
int files_console(long from, msg_t *m, const char *data)
{
    helper_t *h = (int)m->w[3] == FILES_CHAN ? &hl : &ho;
    if (m->w[0] == CON_READ) { h->reader = from; h->want = m->w[1]; pump(h); return 0; }
    if (m->w[0] != CON_WRITE) { reply_val(from, m->w[0] == CON_ECHO ? 0 : -ENOSYS); return 0; }
    reply_val(from, (long)m->rlen);
    return bytes_in(h, data, m->rlen);
}
static void stop_helper(helper_t *h)
{
    if (h->pid > 0) sys_kill(h->pid);
    for (int i = 0; i < h->nq; i++) free(h->q[i]);
    h->pid = 0; h->nq = h->busy = 0; h->reader = 0;
}
void files_ended(int pid)
{
    helper_t *h = pid == hl.pid ? &hl : pid == ho.pid ? &ho : 0;
    if (!h || pid <= 0) return;
    int was = h->busy;
    for (int i = 0; i < h->nq; i++) free(h->q[i]);
    h->pid = 0; h->nq = h->busy = 0; h->reader = 0;
    if (h == &hl) loading = 0;
    if (was) { set_status("The files program stopped.", 1); load(); }
}

/* ---- Reading a folder. */
static void load(void)
{
    nrent = 0;
    sel_none();
    load_err = 0;
    if (remote(cwd)) {
        for (int i = 0; i < hl.nq; i++) if (hl.kind[i] == K_LS && i > 0) { free(hl.q[i]); memmove(hl.q + i, hl.q + i + 1, (size_t)(hl.nq - i - 1) * sizeof *hl.q); memmove(hl.kind + i, hl.kind + i + 1, (size_t)(hl.nq - i - 1) * sizeof *hl.kind); hl.nq--; i--; }
        loading = 1;
        run1(&hl, K_LS, "ls", cwd, 0);
        return;
    }
    nent = 0; cur = anchor = -1; scroll = 0; loading = 0;
    if (!atlas_may(cwd, 0)) { say("atlas: files %s: not allowed\n", cwd); relist(); return; }
    long h = fs_open(cwd, FS_RDONLY | FS_DIRECTORY, 0);
    if (h < 0) { relist(); return; }
    static char buf[4096];
    char name[256];
    uint64_t cs = 0, ino;
    long n;
    int type;
    while ((n = fs_readdir(h, &cs, buf, sizeof buf)) > 0)
        for (const char *p = buf; fs_dirent(&p, buf + n, &ino, &type, name); ) {
            if (!strcmp(name, ".") || !strcmp(name, "..") || (type != 4 && type != 8 && type != 10)) continue;
            char path[PL];
            join(path, sizeof path, cwd, name);
            siefs_stat_t st;
            int ok = fs_stat(path, &st, 0) == 0, dir = ok ? (st.mode & SIEFS_IFMT) == SIEFS_IFDIR : type == 4;
            add_ent(&ent, &nent, &cap, name, dir, ok && !dir ? st.size : 0, ok ? st.mtime / 1000000000 : 0);
        }
    fs_close(h);
    relist();
    say("atlas: files %s: %d entries\n", cwd, nvis);
}
static void go(const char *place)
{
    strlcpy(cwd, place, sizeof cwd);
    size_t n = strlen(cwd);
    while (n > (size_t)root_len(cwd) && cwd[n - 1] == '/') cwd[--n] = 0;
    filter[0] = 0;
    if (!status_err || !busy_op()) status[0] = 0;
    load();
}

static void places(void)                 /* the sidebar: this computer's, then the saved ones */
{
    static const char *mine[] = { "Home", "", "Downloads", "/Downloads", "Documents", "/Documents", "Computer", 0 };
    npl = 0;
    for (int i = 0; i < 8; i += 2) {
        char p[PL];
        if (!mine[i + 1]) strlcpy(p, "/", sizeof p);
        else { strlcpy(p, atlas_home(), sizeof p); strlcpy(p + strlen(p), mine[i + 1], sizeof p - strlen(p)); }
        siefs_stat_t st;
        if (i && mine[i + 1] && fs_stat(p, &st, 0)) continue;
        strlcpy(pl[npl].name, mine[i], sizeof pl[0].name);
        strlcpy(pl[npl].place, p, sizeof pl[0].place);
        pl[npl++].saved = 0;
    }
    run1(&hl, K_PLACES, "places", 0, 0);
}

void files_open(const char *dir)
{
    go(dir);
    places();
}
void files_close(void)
{
    stop_helper(&hl); stop_helper(&ho);
    free(ent); free(rent); free(vis); free(fclip);
    ent = rent = 0; vis = 0; fclip = 0;
    nent = nrent = cap = rcap = nvis = vcap = nclip = clip_cut = 0;
    form = FM_NONE; status[0] = 0; npl = 0;
    wipe(fv, sizeof fv);
}
const char *files_dir(void) { return cwd; }

/* The snapshots of this folder's volume: the nearest folder at or above it
 * that has a ".snapshots" (a volume's root). */
static void snapshots(void)
{
    char p[PL + 16], *s;
    siefs_stat_t st;
    if (remote(cwd)) return;
    strlcpy(p, cwd, sizeof cwd);
    if ((s = strstr_snap(p))) *s = 0;                    /* (inside one already: from its volume) */
    if (!p[0]) strlcpy(p, "/", sizeof p);
    for (;;) {
        size_t n = strlen(p);
        strlcpy(p + n, n > 1 ? "/.snapshots" : ".snapshots", sizeof p - n);
        if (!fs_stat(p, &st, 0)) { go(p); return; }
        p[n] = 0;
        s = 0;
        for (char *q = p; *q; q++) if (*q == '/') s = q;
        if (!s || n <= 1) return;
        if (s == p) p[1] = 0; else *s = 0;
    }
}
static void up(void)
{
    char p[PL];
    if ((int)strlen(cwd) <= root_len(cwd)) return;
    parent_of(cwd, p, sizeof p);
    go(p);
}
static void downloads(char *out, size_t cap_)
{
    join(out, cap_, atlas_home(), "Downloads");
    siefs_stat_t st;
    if (fs_stat(out, &st, 0)) {                          /* (made by the desktop, root: the user's) */
        acct_user_t u;
        fs_mkdir(out, 0755);
        if (!acct_user(0, atlas_uid(), &u)) fs_chown(out, u.uid, u.gid);
    }
}
static void activate(int r)
{
    if (r < 0 || r >= nvis) return;
    int i = vis[r];
    char path[PL];
    path_of(i, path, sizeof path);
    if (ent[i].dir) { go(path); return; }
    if (remote(path)) {                                  /* another computer's: into ~/Downloads, then opened */
        char d[PL];
        downloads(d, sizeof d);
        join(fetched, sizeof fetched, d, ent[i].name);
        set_status("Copying into Downloads...", 0);
        run1(&ho, K_FETCH, "cp", path, d);
        return;
    }
    size_t l = strlen(path);
    if (mail_pick(path)) return;                         /* (Mail's Attach) */
    if (l > 4 && !strcmp(path + l - 4, ".app")) atlas_run_app(path);
    else atlas_open_file(path);
}

/* ---- What can be done. */
#define HA_PLACES (-500)                 /* (files_menu: the menu of places) */
enum { B_NEWDIR, B_RENAME, B_COPY, B_CUT, B_PASTE, B_DELETE, B_HIDDEN, B_REFRESH, B_CONNECT, B_STOP,
       B_OPEN, B_DOWNLOAD, B_COPYPATH, B_ALL, B_FILTERX, B_PLACES, B_N };
static const char *bname[B_N] = { "New folder", "Rename", "Copy", "Cut", "Paste", "Delete", "Hidden", "Refresh",
                                  "Connect", "Stop", "Open", "Download", "Copy path", "Select all", "x", "Places" };
static int plx, ply;                     /* where Places is: its menu opens there */

/* The selected places in batches of commands: "cmd [flag] PLACE... [last]". */
static void batch(int kind, const char *cmd, const char *flag, const char *last, int only_sel, const char *const *list, int nl)
{
    const char *w[64];
    char *paths = malloc((size_t)(only_sel ? nvis : nl) * PL + 1);
    if (!paths) return;
    int n = 0, k0 = 1 + (flag != 0);
    size_t len = 0, used = 0;
    w[0] = cmd;
    if (flag) w[1] = flag;
    int total = only_sel ? nvis : nl;
    for (int r = 0; r <= total; r++) {
        const char *p = 0;
        if (r < total) {
            if (only_sel) { if (!ent[vis[r]].sel) continue; path_of(vis[r], paths + used, PL); p = paths + used; used += strlen(p) + 1; }
            else p = list[r];
            if (strchr(p, '\t') || strchr(p, '\n')) continue;
        }
        if (n && (!p || n + k0 >= 62 || len + strlen(p) + (last ? strlen(last) : 0) > CMDMAX)) {
            if (last) w[k0 + n++] = last;
            hrun(&ho, kind, w, k0 + n);
            n = 0; len = 0;
        }
        if (p) { w[k0 + n++] = p; len += strlen(p) + 1; }
    }
    free(paths);
}
static void copy_sel(int cut)
{
    uint64_t b;
    int n = nsel(&b);
    if (!n && cur >= 0) { ent[vis[cur]].sel = 1; n = 1; }
    if (!n) return;
    free(fclip);
    fclip = malloc((size_t)n * PL + 1);
    if (!fclip) return;
    size_t k = 0;
    nclip = 0;
    for (int r = 0; r < nvis; r++) if (ent[vis[r]].sel) { path_of(vis[r], fclip + k, PL); k += strlen(fclip + k) + 1; nclip++; }
    clip_cut = cut;
    char s[80], *p = s + num(s, nclip);
    strlcpy(p, nclip == 1 ? (cut ? " item to move: Paste where it goes." : " item copied: Paste where it goes.")
                          : (cut ? " items to move: Paste where they go." : " items copied: Paste where they go."), sizeof s - (p - s));
    set_status(s, 0);
    say("atlas: files: %s %d\n", cut ? "cut" : "copied", nclip);
}
static int name_here(const char *name) { for (int i = 0; i < nent; i++) if (!strcmp(ent[i].name, name)) return 1; return 0; }
static void paste(int how)               /* how: 0 ask if names are taken, 1 replace, 2 keep what is there */
{
    if (!nclip || !fclip) return;
    const char **l = malloc((size_t)nclip * sizeof *l);
    if (!l) return;
    int clash = 0, n = 0;
    for (const char *p = fclip; n < nclip; p += strlen(p) + 1) {
        char par[PL];
        parent_of(p, par, sizeof par);
        const char *b = base_name(p);
        if (!strcmp(par, cwd)) {                         /* here already: a copy beside it, "NAME copy" */
            if (clip_cut) { n++; continue; }
            char d[PL + 16], nm[300];
            for (int k = 1; k < 100; k++) {
                size_t m = strlcpy(nm, b, sizeof nm - 16);
                const char *x = 0;
                for (const char *q = nm + 1; *q; q++) if (*q == '.') x = q;
                char ext[64] = "";
                if (x && strlen(x) < sizeof ext) { strlcpy(ext, x, sizeof ext); nm[x - nm] = 0; m = strlen(nm); }
                strlcpy(nm + m, " copy", sizeof nm - m);
                if (k > 1) { m = strlen(nm); nm[m] = ' '; nm[m + 1 + num(nm + m + 1, k)] = 0; }
                strlcpy(nm + strlen(nm), ext, sizeof nm - strlen(nm));
                if (!name_here(nm)) break;
            }
            join(d, sizeof d, cwd, nm);
            run1(&ho, K_OP, "cp", p, d);
            n++;
            continue;
        }
        clash += name_here(b);
        l[n++] = p;
    }
    int m = 0;
    for (int i = 0; i < n; i++) if (l[i]) l[m++] = l[i];
    if (clash && !how) { form = FM_REPLACE; free(l); return; }
    if (m) {
        set_status(clip_cut ? "Moving..." : "Copying...", 0);
        if (clip_cut && how == 1) {                          /* (a move onto a name taken: what is there goes first) */
            const char **t = malloc((size_t)m * sizeof *t);
            char *b = t ? malloc((size_t)m * PL) : 0;
            int k = 0;
            for (int i = 0; b && i < m; i++) if (name_here(base_name(l[i]))) { join(b + k * PL, PL, cwd, base_name(l[i])); t[k] = b + k * PL; k++; }
            if (k) batch(K_OP, "rm", "-r", 0, 0, t, k);
            free(b); free(t);
        }
        batch(K_OP, clip_cut ? "mv" : "cp", how == 2 ? "-n" : 0, cwd, 0, l, m);
    }
    free(l);
    if (!busy_op()) load();
}
static void del_sel(int sure)
{
    if (!nsel(0) && cur >= 0) ent[vis[cur]].sel = 1;
    if (!nsel(0)) return;
    if (!sure) { form = FM_DELETE; return; }
    set_status("Deleting...", 0);
    batch(K_OP, "rm", "-r", 0, 1, 0, 0);
}
static void ask_name(int f)
{
    form = f; ffield = 0;
    if (f == FM_RENAME) {
        if (cur < 0 || cur >= nvis) { form = FM_NONE; return; }
        strlcpy(fv[0], ent[vis[cur]].name, sizeof fv[0]);
        path_of(vis[cur], ftarget, sizeof ftarget);
    } else {
        strlcpy(fv[0], "New folder", sizeof fv[0]);
        for (int k = 2; name_here(fv[0]) && k < 100; k++) { strlcpy(fv[0], "New folder ", sizeof fv[0]); fv[0][11 + num(fv[0] + 11, k)] = 0; }
    }
}
static void name_done(void)
{
    char *nm = fv[0], p[PL];
    while (*nm == ' ') nm++;
    size_t n = strlen(nm);
    while (n && nm[n - 1] == ' ') nm[--n] = 0;
    if (!n || strchr(nm, '/') || strchr(nm, '\t') || !strcmp(nm, ".") || !strcmp(nm, "..")) { set_status("Not a name: no / and not empty.", 1); return; }
    join(p, sizeof p, cwd, nm);
    if (form == FM_RENAME) {
        if (strcmp(base_name(ftarget), nm)) {
            if (name_here(nm)) { set_status("That name is taken here.", 1); return; }
            run1(&ho, K_OP, "mv", ftarget, p);
        }
    } else {
        if (name_here(nm)) { set_status("That name is taken here.", 1); return; }
        run1(&ho, K_OP, "mkdir", p, 0);
    }
    form = FM_NONE;
}
static void esc_into(char *o, size_t cap_, const char *s)   /* a user name or password in a URL: @ : / ; % as %XX */
{
    size_t k = strlen(o);
    for (; *s && k + 4 < cap_; s++) {
        if (strchr("@:/;% \t", *s)) { o[k++] = '%'; o[k++] = "0123456789ABCDEF"[(uint8_t)*s >> 4]; o[k++] = "0123456789ABCDEF"[*s & 15]; }
        else o[k++] = *s;
    }
    o[k] = 0;
}
static void give_pass(const char *url, const char *pw, const char *remember)
{
    char host[128], user[64];
    who(url, host, user);
    const char *w[4] = { "pass", host, user, pw };
    hrun(&hl, K_PASS, w, 4);
    hrun(&ho, K_PASS, w, 4);
    if (remember) {                                      /* (its name: the server, as typed) */
        const char *sv[4] = { "save", remember, url, pw };
        hrun(&hl, K_SAVE, sv, 4);
    }
}
static void connect_done(void)
{
    char url[PL] = "";
    if (!fv[FV_SERVER][0] || strchr(fv[FV_SERVER], '/')) { set_status("Which server? A name or an address.", 1); return; }
    strlcpy(url, fsmb ? "smb://" : "ftp://", sizeof url);
    if (fv[FV_USER][0]) { esc_into(url, sizeof url, fv[FV_USER]); strlcpy(url + strlen(url), "@", 2); }
    strlcpy(url + strlen(url), fv[FV_SERVER], sizeof url - strlen(url));
    strlcpy(url + strlen(url), "/", 2);
    const char *p = fv[FV_PATH];
    while (*p == '/') p++;
    strlcpy(url + strlen(url), p, sizeof url - strlen(url));
    if (fv[FV_USER][0] && fv[FV_PASS][0]) give_pass(url, fv[FV_PASS], fremember ? fv[FV_SERVER] : 0);
    else if (fremember) { const char *sv[3] = { "save", fv[FV_SERVER], url }; hrun(&hl, K_SAVE, sv, 3); }
    wipe(fv[FV_PASS], sizeof fv[FV_PASS]);
    form = FM_NONE;
    say("atlas: files: connect %s\n", url);
    go(url);
}
static void pass_done(void)
{
    char url[PL];
    static char cmd[sizeof ask_cmd];
    strlcpy(url, asked, sizeof url);
    strlcpy(cmd, ask_cmd, sizeof cmd);
    helper_t *h = ask_h ? ask_h : &hl;
    char host[128], user[64];
    who(url, host, user);
    give_pass(url, fv[FV_PASS], fremember ? host : 0);
    wipe(fv[FV_PASS], sizeof fv[FV_PASS]);
    form = FM_NONE;
    if (h == &hl && !memcmp(cmd, "ls\t", 3)) { load(); return; }
    char *w[64]; int n = 0;                              /* (the command again, as it was) */
    for (char *s = cmd; *s && n < 64; ) { w[n++] = s; s = strchr(s, '\t'); if (!s) break; *s++ = 0; }
    status[0] = 0;
    hrun(h, ask_kind, (const char *const *)w, n);
}

static void act(int b)
{
    if (b != B_STOP && form != FM_NONE && b != B_HIDDEN) form = FM_NONE;
    switch (b) {
    case B_NEWDIR: ask_name(FM_MKDIR); break;
    case B_RENAME: if (cur < 0 && nsel(0) == 1) for (int r = 0; r < nvis; r++) if (ent[vis[r]].sel) cur = r; ask_name(FM_RENAME); break;
    case B_COPY: copy_sel(0); break;
    case B_CUT: copy_sel(1); break;
    case B_PASTE: paste(0); break;
    case B_DELETE: del_sel(0); break;
    case B_HIDDEN: hidden = !hidden; relist(); say("atlas: files: hidden %s\n", hidden ? "shown" : "not shown"); break;
    case B_REFRESH: load(); break;
    case B_CONNECT: form = FM_CONNECT; ffield = FV_SERVER; memset(fv, 0, sizeof fv); fremember = 1; break;
    case B_STOP: if (ho.pid > 0 && ho.busy) { kill(ho.pid, SIGINT); for (int i = 1; i < ho.nq; i++) free(ho.q[i]); if (ho.nq > 1) ho.nq = 1; set_status("Stopping...", 0); } break;
    case B_OPEN: activate(cur); break;
    case B_DOWNLOAD: {
        char d[PL];
        downloads(d, sizeof d);
        set_status("Copying into Downloads...", 0);
        batch(K_OP, "cp", 0, d, 1, 0, 0);
        break;
    }
    case B_COPYPATH: {
        clip_n = 0;
        for (int r = 0; r < nvis; r++) if (ent[vis[r]].sel || (r == cur && !nsel(0))) {
            char p[PL];
            path_of(vis[r], p, sizeof p);
            if (clip_n) clip[clip_n++] = ' ';
            clip_n += (int)strlcpy(clip + clip_n, p, sizeof clip - clip_n);
            if (clip_n >= (int)sizeof clip) clip_n = sizeof clip - 1;
        }
        set_status("The path is on the clipboard.", 0);
        break;
    }
    case B_ALL: for (int r = 0; r < nvis; r++) ent[vis[r]].sel = 1; break;
    case B_FILTERX: filter[0] = 0; relist(); break;
    case B_PLACES: files_menu(HA_PLACES, plx, ply); break;
    }
}

/* ---- Drawing. */
#define HA_UP     (-2)
#define HA_SNAP   (-3)
#define HA_CRUMB  (-10)                  /* hit box args: HA_CRUMB - 1 - k (k -1: the top) */
#define HA_BTN    (-100)                 /* - b */
#define HA_SORT   (-200)                 /* - column */
#define HA_PLACE  (-300)                 /* - place */
#define HA_FORM   (-400)                 /* - item: the fields, then buttons */
enum { FI_SMB = FV_N, FI_FTP, FI_REMEMBER, FI_OK, FI_CANCEL, FI_ALT };
static int X0, Y0, X1, Y1, LY, LX, LYE;  /* the window; the list's top, left, bottom */
static int rows(void) { return (LYE - LY - 4) / ROW; }

static void button(int *x, int y, int b, int lit, int xe)
{
    int w = tws(bname[b], 2) + 28;
    if (*x + w > xe) return;
    int x1 = pill(*x, y, bname[b], lit, H_FILE, HA_BTN - b);
    if (atlas_debug) say("atlas: dbg filebtn %s at %d %d\n", bname[b], (*x + x1) / 2, y + 21);
    *x = x1 + 8;
}
static void ffield_draw(int x, int y, int xe, int f, const char *label_)
{
    const char *t = fv[f];
    int lit = ffield == f, n = (int)strlen(t), fr = 0;
    char st[64];
    if (f == FV_PASS) { n = n < 63 ? n : 63; memset(st, '*', (size_t)n); t = st; }
    label(x, y + 12, label_, 2, C_DIM);
    int fx = x + 150;
    while (fr < n && text_fit(t + fr, n - fr, SF(2), xe - fx - 32) < n - fr) fr++;
    dl_rect(fx, y, xe, y + 44, 10, C_FIELD);
    dl_frame(fx, y, xe, y + 44, 10, lit ? 2 : 1, lit ? C_ACC : C_LINE);
    dl_text(fx + 14, y + 11, t + fr, n - fr, SF(2), C_TXT, fx, y, xe - 10, y + 44);
    if (lit) { int w = text_sw(t + fr, n - fr, SF(2)); dl_rect(fx + 16 + w, y + 10, fx + 26 + w, y + 34, 0, C_ACC); }
    hitbox(fx, y, xe, y + 44, H_FILE, HA_FORM - f);
    if (atlas_debug) say("atlas: dbg filefield %d at %d %d\n", f, (fx + xe) / 2, y + 22);
}
static int fbutton(int x, int y, const char *s, int lit, int item)
{
    int x1 = pill(x, y, s, lit, H_FILE, HA_FORM - item);
    if (atlas_debug) say("atlas: dbg fileform %s at %d %d\n", s, (x + x1) / 2, y + 21);
    return x1 + 10;
}
static void form_draw(void)              /* a card over the list */
{
    int w = X1 - LX - 40 < 760 ? X1 - LX - 40 : 760;
    int h = form == FM_CONNECT ? 420 : form == FM_PASS ? 250 : form == FM_DELETE || form == FM_REPLACE ? 170 : 190;
    int x0 = (LX + X1) / 2 - w / 2, y0 = LY + 10, x1 = x0 + w, y = y0 + 22;
    if (y0 + h > Y1 - 10) y0 = Y1 - 10 - h > Y0 + TOP ? Y1 - 10 - h : Y0 + TOP, y = y0 + 22;
    hitbox(x0, y0, x1, y0 + h, H_FILE, HA_FORM - 99);
    dl_rect(x0 + 6, y0 + 8, x1 + 6, y0 + h + 8, 18, 0x40000000);
    dl_rect(x0, y0, x1, y0 + h, 18, C_PANEL);
    dl_frame(x0, y0, x1, y0 + h, 18, 1, C_LINE);
    char t[PL + 64];
    const char *ok = "OK";
    if (form == FM_RENAME || form == FM_MKDIR) {
        label(x0 + 24, y, form == FM_RENAME ? "Rename" : "New folder", 3, C_ACCT);
        ffield_draw(x0 + 24, y + 56, x1 - 24, 0, "Name");
        ok = form == FM_RENAME ? "Rename" : "Make it";
        y += 124;
    } else if (form == FM_CONNECT) {
        label(x0 + 24, y, "Connect to a server", 3, C_ACCT);
        int x = x0 + 24;
        y += 52;
        x = fbutton(x, y, "Windows share (SMB)", fsmb, FI_SMB);
        fbutton(x, y, "FTP", !fsmb, FI_FTP);
        y += 56;
        ffield_draw(x0 + 24, y, x1 - 24, FV_SERVER, "Server"); y += 54;
        ffield_draw(x0 + 24, y, x1 - 24, FV_PATH, fsmb ? "Share" : "Folder"); y += 54;
        ffield_draw(x0 + 24, y, x1 - 24, FV_USER, "User"); y += 54;
        ffield_draw(x0 + 24, y, x1 - 24, FV_PASS, "Password"); y += 58;
        ok = "Connect";
        const char *note = !fsmb ? "FTP sends the password and the files unencrypted." : !fv[FV_USER][0] ? "No user: as a guest. No share: the server's shares." : "";
        dl_text(x0 + 24, y - 6, note, strlen(note), SSS, fsmb ? C_DIM : C_ERR, x0, y0, x1 - 10, y0 + h);
        y += 22;
    } else if (form == FM_PASS) {
        char host[128], user[64];
        who(asked, host, user);
        label(x0 + 24, y, "Password", 3, C_ACCT);
        strlcpy(t, user, sizeof t); strlcpy(t + strlen(t), " on ", sizeof t - strlen(t)); strlcpy(t + strlen(t), host, sizeof t - strlen(t));
        label(x0 + 24, y + 46, t, 2, C_DIM);
        ffield_draw(x0 + 24, y + 84, x1 - 24, FV_PASS, "Password");
        y += 150;
    } else {
        uint64_t b;
        int n = form == FM_DELETE ? nsel(&b) : nclip;
        char *p = t + strlcpy(t, form == FM_DELETE ? "Delete " : "", sizeof t);
        if (form == FM_DELETE) {
            if (n == 1) for (int r = 0; r < nvis; r++) { if (ent[vis[r]].sel) { strlcpy(p, ent[vis[r]].name, 200); break; } }
            else { p += num(p, n); strlcpy(p, " items", 8); }
            strlcpy(t + strlen(t), " for good?", sizeof t - strlen(t));
        } else strlcpy(t, "Some of these names are taken here.", sizeof t);
        label(x0 + 24, y + 8, t, 2, C_TXT);
        ok = form == FM_DELETE ? "Delete" : "Replace";
        y += 62;
    }
    int x = x0 + 24;
    x = fbutton(x, y, ok, 1, FI_OK);
    if (form == FM_REPLACE) x = fbutton(x, y, "Keep them", 0, FI_ALT);
    if (form == FM_CONNECT || form == FM_PASS) x = fbutton(x, y, "Remember", fremember, FI_REMEMBER);
    fbutton(x, y, "Cancel", 0, FI_CANCEL);
}

void files_draw(int x0, int y0, int x1, int y1, int focused)
{
    (void)focused;
    X0 = x0; Y0 = y0; X1 = x1; Y1 = y1;
    hitbox(x0, y0 + TOP, x1, y1, H_FILE, -1);
    int ty = y0 + TOP, rem = remote(cwd);                 /* the bar: Up, the place */
    int ux = pill(x0 + 14, ty, "Up", 0, H_FILE, HA_UP);
    if (atlas_debug) say("atlas: dbg fileup at %d %d\n", x0 + 40, ty + 21);
    int sx = x1 - 16;
    if (!rem) {
        sx = x1 - 16 - (tws("Snapshots", 2) + 28);       /* Snapshots, at the right end */
        pill(sx, ty, "Snapshots", strstr_snap(cwd) != 0, H_FILE, HA_SNAP);
        if (atlas_debug) say("atlas: dbg filesnap at %d %d\n", sx + 60, ty + 21);
    }
    {                                                    /* the place: each part a link, the last one bold */
        int x = ux + 16, parts = 0, rl = root_len(cwd);
        char host[128], user[64];
        for (const char *q = cwd + rl; *q; q++) parts += *q == '/' && q[1];
        if (cwd[rl]) parts++;
        const char *p = cwd + rl;
        if (rem) { who(cwd, host, user); }
        for (int k = -1; k < parts && x < sx - 40; k++) {
            const char *s = k < 0 ? (rem ? host : "/") : p;
            int l = k < 0 ? (int)strlen(s) : 0;
            if (k >= 0) { while (s[l] && s[l] != '/') l++; p = s + l + (s[l] == '/'); }
            int last = k == parts - 1, w = text_sw(s, l, SF(2));
            dl_text(x, ty + 10, s, l, SF(2), last ? C_TXT : C_DIM, x0, ty, sx - 12, ty + 42);
            if (last) dl_text(x + 1, ty + 10, s, l, SF(2), C_TXT, x0, ty, sx - 12, ty + 42);
            else hitbox(x - 4, ty + 4, x + w + 4, ty + 38, H_FILE, HA_CRUMB - 1 - k);
            if (!last && atlas_debug) say("atlas: dbg crumb %d at %d %d\n", k, x + w / 2, ty + 21);
            x += w;
            if (!last) { dl_text(x + 9, ty + 12, ">", 1, SSS, C_LINE, x0, ty, sx - 12, ty + 42); x += 30; }
        }
    }
    int by = ty + BAR, bx = x0 + 14, n_ = nsel(0) + (cur >= 0 && !nsel(0));  /* the buttons */
    int rw = tws("Connect", 2) + tws("Hidden", 2) + tws("Places", 2) + 3 * 28 + 16, bend = x1 - 14 - rw - 8;
    button(&bx, by, B_NEWDIR, 0, bend);
    if (n_) { button(&bx, by, B_RENAME, 0, bend); button(&bx, by, B_COPY, 0, bend); button(&bx, by, B_CUT, 0, bend); }
    if (nclip) button(&bx, by, B_PASTE, 1, bend);
    if (n_) button(&bx, by, B_DELETE, 0, bend);
    int rx = x1 - 14 - rw;
    if (rx > bx) {
        button(&rx, by, B_HIDDEN, hidden, x1);
        plx = rx; ply = by + 44;
        button(&rx, by, B_PLACES, 0, x1);
        button(&rx, by, B_CONNECT, 0, x1);
    }

    int side = x1 - x0 > 780, top = by + BAR, sy1 = y1 - STATH;
    LX = side ? x0 + SIDEW : x0;
    dl_rect(x0 + 2, top, x1 - 2, y1 - 2, 0, C_TERM);
    if (side) {                                          /* the places */
        dl_rect(x0 + 2, top, LX, y1 - 2, 0, C_PANEL);
        int y = top + 12, net = 0;
        dl_text(x0 + 18, y, "PLACES", 6, SSS, C_DIM, 0, 0, SW, SH);
        y += 28;
        for (int k = 0; k < npl && y < sy1 - 40; k++) {
            if (pl[k].saved && !net) { y += 8; dl_text(x0 + 18, y, "NETWORK", 7, SSS, C_DIM, 0, 0, SW, SH); y += 28; net = 1; }
            int on = !strcmp(pl[k].place, cwd);
            if (on) dl_rect(x0 + 8, y - 4, LX - 8, y + 30, 8, C_SEL);
            icon(pl[k].saved ? I_WINDOW : I_FOLDER, x0 + 14, y - 1);
            dl_text(x0 + 50, y + 4, pl[k].name, strlen(pl[k].name), SF(2), C_TXT, x0, y - 4, LX - 10, y + 30);
            hitbox(x0 + 8, y - 4, LX - 8, y + 30, H_FILE, HA_PLACE - k);
            if (atlas_debug) say("atlas: dbg fileplace %s at %d %d\n", pl[k].name, x0 + 90, y + 13);
            y += 38;
        }
        if (!net) { y += 8; dl_text(x0 + 18, y, "NETWORK", 7, SSS, C_DIM, 0, 0, SW, SH); y += 28; }
        if (y < sy1 - 30) {
            dl_text(x0 + 22, y + 4, "+ Connect...", 12, SF(2), C_ACCT, x0, y - 4, LX - 10, y + 30);
            hitbox(x0 + 8, y - 4, LX - 8, y + 30, H_FILE, HA_BTN - B_CONNECT);
            if (atlas_debug) say("atlas: dbg fileconnect at %d %d\n", x0 + 90, y + 13);
        }
    }
    int hy = top, ly = hy + HEAD;                        /* the columns' header */
    int zx = x1 - 24 - SIZEW, kx = zx - KINDW, dx = kx - DATEW;
    int wide = dx > LX + 52 + tw(14, 2), mid = kx > LX + 52 + tw(12, 2);   /* (room for the date; the kind) */
    if (!wide) dx = kx;
    if (!mid) kx = dx = zx;
    static const char *col[4] = { "NAME", "MODIFIED", "KIND", "SIZE" };
    int cx[4] = { LX + 52, dx, kx, x1 - 24 - text_sw("SIZE", 4, SSS) }, cxe[4] = { dx - 8, kx - 8, zx - 8, x1 - 8 };
    for (int c = 0; c < 4; c++) {
        if ((c == 1 && !wide) || (c == 2 && !mid)) continue;
        dl_text(cx[c], hy + 8, col[c], strlen(col[c]), SSS, sortc == c ? C_TXT : C_DIM, 0, 0, SW, SH);
        if (sortc == c) dl_text(cx[c] + text_sw(col[c], strlen(col[c]), SSS) + 6, hy + 8, sortd ? "v" : "^", 1, SSS, C_TXT, 0, 0, SW, SH);
        hitbox(c ? cx[c] - 6 : LX + 6, hy, c == 3 ? x1 - 6 : cxe[c], ly, H_FILE, HA_SORT - c);
        if (atlas_debug) say("atlas: dbg filecol %s at %d %d\n", col[c], cx[c] + 20, hy + 14);
    }
    dl_rect(LX + 10, ly - 1, x1 - 10, ly, 0, C_LINE);
    LY = ly; LYE = sy1;
    int n = rows();
    if (cur >= 0 && cur < scroll) scroll = cur;
    if (cur >= scroll + n && n > 0) scroll = cur - n + 1;
    if (scroll > nvis - n) scroll = nvis - n;
    if (scroll < 0) scroll = 0;
    if (!nvis) {                                         /* nothing: say why, in the middle */
        const char *m = loading ? "Loading..." : load_err ? "Cannot open this place" : filter[0] ? "No names with these letters"
                      : !rem && !atlas_may(cwd, 0) ? "You may not read this folder" : "This folder is empty";
        label((LX + x1) / 2 - tws(m, 2) / 2, (ly + sy1) / 2 - KH, m, 2, C_DIM);
    }
    for (int r = 0; r < n && scroll + r < nvis; r++) {
        int i = vis[scroll + r], y = ly + 4 + r * ROW;
        fent_t *e = &ent[i];
        if (e->sel) dl_rect(LX + 6, y, x1 - 6, y + ROW - 2, 6, C_SEL);
        else if (r & 1) dl_rect(LX + 6, y, x1 - 6, y + ROW - 2, 6, C_PANEL);
        if (scroll + r == cur && focused) dl_frame(LX + 6, y, x1 - 6, y + ROW - 2, 6, 1, C_ACC);
        size_t l = strlen(e->name);
        int app = !e->dir && l > 4 && !strcmp(e->name + l - 4, ".app");
        icon(e->dir ? I_FOLDER : app ? I_APP : I_FILE, LX + 16, y + 4);
        uint32_t tc = e->name[0] == '.' ? C_DIM : C_TXT;
        dl_text(LX + 52, y + 6, e->name, l, SF(2), tc, LX, y, dx - 16, y + ROW);
        if (e->dir) dl_text(LX + 53, y + 6, e->name, l, SF(2), tc, LX, y, dx - 16, y + ROW);   /* (folders bold) */
        if (wide && e->mtime > 0) { char d[20]; date_str(e->mtime * 1000000000LL, d); dl_text(dx, y + 8, d, 16, SSS, C_DIM, 0, 0, kx - 8, SH); }
        if (mid) { const char *kd = kind_of(e); dl_text(kx, y + 8, kd, strlen(kd), SSS, C_DIM, 0, 0, zx - 8, SH); }
        char sz[24];
        if (e->dir) strlcpy(sz, "-", sizeof sz); else fmt_size(sz, e->size);
        dl_text(x1 - 24 - text_sw(sz, strlen(sz), SSS), y + 8, sz, strlen(sz), SSS, C_DIM, 0, 0, SW, SH);
        hitbox(LX + 6, y, x1 - 6, y + ROW - 2, H_FILE, scroll + r);
        if (atlas_debug) say("atlas: dbg file %s at %d %d\n", e->name, LX + 120, y + ROW / 2);
    }
    /* the status line: what is chosen, or what is being done (Stop), or what went wrong */
    dl_rect(LX + 10, sy1, x1 - 10, sy1 + 1, 0, C_LINE);
    char st[260];
    int sxe = x1 - 16;
    if (ho.busy || ho.nq) {
        int bx1 = x1 - 16 - (tws("Stop", 2) + 28);
        pill(bx1, sy1 + 2, "Stop", 0, H_FILE, HA_BTN - B_STOP);
        if (atlas_debug) say("atlas: dbg filebtn Stop at %d %d\n", bx1 + 30, sy1 + 23);
        sxe = bx1 - 12;
        int pw = 160, px = sxe - pw;
        dl_rect(px, sy1 + 18, sxe, sy1 + 26, 4, C_PANEL);
        if (ptotal) dl_rect(px, sy1 + 18, px + (int)((uint64_t)pw * (pdone > ptotal ? ptotal : pdone) / ptotal), sy1 + 26, 4, C_ACC);
        sxe = px - 12;
        char *p = st + strlcpy(st, status[0] && !status_err ? status : "Working...", sizeof st);
        if (pname[0]) { strlcpy(p, " ", 2); strlcpy(p + 1, pname, sizeof st - (p - st) - 1); }
        dl_text(LX + 16, sy1 + 12, st, strlen(st), SSS, C_DIM, LX, sy1, sxe, y1);
    } else if (status[0]) {
        dl_text(LX + 16, sy1 + 12, status, strlen(status), SSS, status_err ? C_ERR : C_DIM, LX, sy1, sxe, y1);
    } else {
        uint64_t b;
        int k = nsel(&b);
        char *p = st + num(st, nvis);
        p += strlcpy(p, nvis == 1 ? " item" : " items", 8);
        if (k) { p += strlcpy(p, ", ", 3); p += num(p, k); p += strlcpy(p, " selected (", 12); fmt_size(p, b); strlcpy(p + strlen(p), ")", 2); }
        else if (cur >= 0 && cur < nvis && ent[vis[cur]].mtime > 0) {
            p += strlcpy(p, "  -  ", 6); p += strlcpy(p, ent[vis[cur]].name, 120);
            p += strlcpy(p, ", changed ", 11); date_str(ent[vis[cur]].mtime * 1000000000LL, p);
        }
        dl_text(LX + 16, sy1 + 12, st, strlen(st), SSS, C_DIM, LX, sy1, sxe, y1);
        if (rem && !memcmp(cwd, "ftp:", 4)) {
            const char *w = "FTP: not encrypted";
            dl_text(x1 - 20 - text_sw(w, strlen(w), SSS), sy1 + 12, w, strlen(w), SSS, C_ERR, 0, 0, SW, SH);
        }
    }
    if (filter[0]) {                                     /* the letters typed: a chip at the bottom */
        char f[80];
        strlcpy(f, "Names with: ", sizeof f); strlcpy(f + 12, filter, sizeof f - 12);
        int fw = text_sw(f, strlen(f), SSS) + 50, fx = x1 - 24 - fw, fy = sy1 - 40;
        dl_rect(fx, fy, x1 - 24, fy + 32, 16, C_ACC);
        dl_text(fx + 14, fy + 7, f, strlen(f), SSS, C_INK, 0, 0, SW, SH);
        dl_text(x1 - 46, fy + 7, "x", 1, SSS, C_INK, 0, 0, SW, SH);
        hitbox(fx, fy, x1 - 24, fy + 32, H_FILE, HA_BTN - B_FILTERX);
    }
    if (form != FM_NONE) form_draw();
}

/* ---- Clicks, keys, the menu. */
static void go_part(int k)
{
    char p[PL];
    strlcpy(p, cwd, sizeof p);
    int rl = root_len(p), n = 0;
    if (k < 0) p[rl] = 0;
    else for (char *q = p + rl; *q; q++) if (*q == '/' && ++n > k) { *q = 0; break; }
    go(p);
}
static void click_row(int r)
{
    int mods = atlas_mods();
    uint64_t t = sys_clock();
    if (mods & 2) { ent[vis[r]].sel = !ent[vis[r]].sel; anchor = r; }
    else if ((mods & 1) && anchor >= 0) {
        sel_none();
        for (int i = anchor < r ? anchor : r; i <= (anchor < r ? r : anchor); i++) ent[vis[i]].sel = 1;
    } else {
        sel_none(); ent[vis[r]].sel = 1; anchor = r;
        if (r == last_row && t - last_t < 450000000) { last_row = -1; cur = r; activate(r); return; }
    }
    cur = r; last_row = r; last_t = t;
}
static void form_click(int item)
{
    if (item < FV_N) { ffield = item; return; }
    if (item == FI_SMB || item == FI_FTP) { fsmb = item == FI_SMB; return; }
    if (item == FI_REMEMBER) { fremember = !fremember; return; }
    if (item == FI_CANCEL) {
        if (form == FM_PASS) { set_status("No password given.", 1); if (loading) load_err = 1; loading = 0; }
        form = FM_NONE; wipe(fv[FV_PASS], sizeof fv[FV_PASS]);
        return;
    }
    if (item == FI_OK || item == FI_ALT) {
        if (form == FM_RENAME || form == FM_MKDIR) name_done();
        else if (form == FM_CONNECT) connect_done();
        else if (form == FM_PASS) pass_done();
        else if (form == FM_DELETE) { form = FM_NONE; del_sel(1); }
        else if (form == FM_REPLACE) { form = FM_NONE; paste(item == FI_ALT ? 2 : 1); }
    }
}
int files_click(int kind, int arg)
{
    if (kind != H_FILE) return 0;
    if (form != FM_NONE) {                               /* a form: its own clicks only (outside: it closes) */
        if (arg <= HA_FORM && arg > HA_FORM - 100) { if (arg != HA_FORM - 99) form_click(HA_FORM - arg); }
        else if (form != FM_PASS) form = FM_NONE;
        return 1;
    }
    if (arg == HA_UP) { up(); return 1; }
    if (arg == HA_SNAP) { snapshots(); return 1; }
    if (arg <= HA_FORM) return 1;
    if (arg <= HA_PLACE) { int k = HA_PLACE - arg; if (k < npl) go(pl[k].place); return 1; }
    if (arg <= HA_SORT) { int c = HA_SORT - arg; if (sortc == c) sortd = !sortd; else { sortc = c; sortd = c == 1 || c == 3; } relist(); return 1; }
    if (arg <= HA_BTN) { act(HA_BTN - arg); return 1; }
    if (arg <= HA_CRUMB) { go_part(HA_CRUMB - 1 - arg); return 1; }
    if (arg < 0) { if (!(atlas_mods() & 3)) { sel_none(); cur = -1; } return 1; }
    if (arg < nvis) click_row(arg);
    return 1;
}
static void menu_pick(int id)
{
    if (id >= 2000) { if (id - 2000 < npl) go(pl[id - 2000].place); }   /* Places' menu: there */
    else if (id >= 1000) {                               /* a saved place: forgotten */
        int k = id - 1000;
        if (k < npl && pl[k].saved) { run1(&hl, K_SAVE, "forget", pl[k].name, 0); set_status("Forgotten.", 0); }
    } else act(id);
}
void files_menu(int arg, int x, int y)
{
    if (form != FM_NONE) return;
    if (arg == HA_PLACES) {
        atlas_menu_begin("Places", menu_pick);
        for (int k = 0; k < npl; k++) {
            if (k && pl[k].saved && !pl[k - 1].saved) atlas_menu_item("", -1);
            atlas_menu_item(pl[k].name, 2000 + k);
        }
        atlas_menu_item("", -1);
        atlas_menu_item("Connect to a server...", B_CONNECT);
        atlas_menu_show(x, y);
        return;
    }
    if (arg <= HA_PLACE && arg > HA_FORM) {
        int k = HA_PLACE - arg;
        if (k >= npl) return;
        atlas_menu_begin(pl[k].name, menu_pick);
        if (pl[k].saved) atlas_menu_item("Forget this place", 1000 + k);
        atlas_menu_item("Connect to a server...", B_CONNECT);
        atlas_menu_show(x, y);
        return;
    }
    if (arg >= 0 && arg < nvis && !ent[vis[arg]].sel) { sel_none(); ent[vis[arg]].sel = 1; cur = anchor = arg; }
    int n = nsel(0), rem = remote(cwd);
    atlas_menu_begin(n == 1 && cur >= 0 ? ent[vis[cur]].name : n ? "Selection" : "Folder", menu_pick);
    if (n == 1) atlas_menu_item(rem && !ent[vis[cur]].dir ? "Open (a copy)" : "Open", B_OPEN);
    if (n && rem) atlas_menu_item("Download", B_DOWNLOAD);
    if (n) { atlas_menu_item("Copy", B_COPY); atlas_menu_item("Cut", B_CUT); }
    if (nclip) atlas_menu_item("Paste", B_PASTE);
    if (n == 1) atlas_menu_item("Rename", B_RENAME);
    if (n) { atlas_menu_item("Copy path", B_COPYPATH); atlas_menu_item("Delete", B_DELETE); }
    atlas_menu_item("", -1);
    atlas_menu_item("New folder", B_NEWDIR);
    atlas_menu_item("Select all", B_ALL);
    atlas_menu_item(hidden ? "Hide hidden files" : "Show hidden files", B_HIDDEN);
    atlas_menu_item("Refresh", B_REFRESH);
    atlas_menu_item("Connect to a server...", B_CONNECT);
    atlas_menu_show(x, y);
}

void files_wheel(int w) { scroll += w * 3; if (scroll < 0) scroll = 0; }

static int form_key(int c)
{
    if (c == 27) { form_click(FI_CANCEL); return 1; }
    if (c == '\n') { form_click(FI_OK); return 1; }
    if (form == FM_DELETE || form == FM_REPLACE) return 1;
    if (c == '\t' || c == KEY_BTAB) {
        if (form == FM_CONNECT) ffield = (ffield + (c == '\t' ? 1 : FV_N - 1)) % FV_N;
        return 1;
    }
    if (c == 22) {                                       /* Ctrl+V: the clipboard's text */
        for (int i = 0; i < clip_n; i++) if (clip[i] >= 32) form_key((uint8_t)clip[i]);
        return 1;
    }
    char *f = fv[ffield];
    size_t n = strlen(f);
    if (c == '\b') { if (n) f[n - 1] = 0; }
    else if (c == 21) f[0] = 0;                          /* Ctrl+U: all of it */
    else if (c >= 32 && c < 127 && n + 1 < sizeof fv[0]) { f[n] = (char)c; f[n + 1] = 0; }
    return 1;
}
int files_key(int c)
{
    if (form != FM_NONE) return form_key(c);
    int n = rows() > 0 ? rows() : 1, sh = atlas_mods() & 1, to = -2;
    if (c == KEY_DOWN) to = cur + 1 < nvis ? cur + 1 : cur < 0 && nvis ? 0 : cur;
    else if (c == KEY_UP) to = cur > 0 ? cur - 1 : nvis ? 0 : -1;
    else if (c == KEY_PGDN) to = cur + n < nvis ? cur + n : nvis - 1;
    else if (c == KEY_PGUP) to = cur > n ? cur - n : nvis ? 0 : -1;
    else if (c == KEY_HOME) to = nvis ? 0 : -1;
    else if (c == KEY_END) to = nvis - 1;
    if (to != -2) {
        if (to < 0) return 1;
        if (sh && anchor >= 0) { sel_none(); for (int i = anchor < to ? anchor : to; i <= (anchor < to ? to : anchor); i++) ent[vis[i]].sel = 1; }
        else { sel_none(); ent[vis[to]].sel = 1; anchor = to; }
        cur = to;
        return 1;
    }
    switch (c) {
    case '\n': activate(cur); return 1;
    case '\b': if (filter[0]) { filter[strlen(filter) - 1] = 0; relist(); } else up(); return 1;
    case 27: if (filter[0]) act(B_FILTERX); else { sel_none(); cur = -1; } return 1;
    case 1: act(B_ALL); return 1;                         /* Ctrl+A */
    case 3: act(B_COPY); return 1;                        /* Ctrl+C */
    case 24: act(B_CUT); return 1;                        /* Ctrl+X */
    case 22: act(B_PASTE); return 1;                      /* Ctrl+V */
    case 14: act(B_NEWDIR); return 1;                     /* Ctrl+N */
    case KEY_DEL: act(B_DELETE); return 1;
    case KEY_F1 + 1: act(B_RENAME); return 1;             /* F2 */
    case KEY_F1 + 4: act(B_REFRESH); return 1;            /* F5 */
    }
    if (c > 32 && c < 127 && strlen(filter) + 1 < sizeof filter) {   /* letters: only the names with them */
        size_t k = strlen(filter);
        filter[k] = (char)c; filter[k + 1] = 0;
        relist();
        if (nvis) { sel_none(); cur = anchor = 0; ent[vis[0]].sel = 1; }
        return 1;
    }
    return 0;
}
