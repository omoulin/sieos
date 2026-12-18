/*
 * packages - The add-on packages in a window (docs/packages.md): what the
 * repository has and what is installed, a filter, Install, Upgrade, Remove,
 * Upgrade all, a package from a file.
 *
 * It does nothing to packages itself: it runs /bin/pkg and reads what it
 * prints, so there is one installer. "pkg list" and "pkg search" run as the
 * user; what changes the system runs as root, started by the accounts
 * server with root's password (AUTH_LOGIN, as su does), asked each time and
 * wiped at once. No password is asked when root is logged in.
 *
 *   main thread: one port ◄── the window's input (a thread waits for it)
 *                         ◄── pkg's terminal (CON_WRITE: lines, "progress N")
 *                         ◄── the kernel: pkg ended
 *
 * Closed while pkg changes something, the window goes but the program stays
 * until pkg is done.
 *
 *   packages [-v]     -v: says what happens on the serial console (tests)
 *
 * Part of SIEOS. (c) Olivier Moulin. SPDX-License-Identifier: GPL-3.0-only
 */
#include "mk.h"
#include "mk/crypto.h"                   /* wipe */
#include "sieos/ui.h"

#define MAXPKG 256
#define INPUT  1                         /* (our own thread) w[1] = the events, w[2] = how many */

typedef struct {
    char name[64], ver[32], have[32], sum[120];   /* ver: the repository's ("": not there); have: installed ("": not) */
    long down, disk;                     /* KiB: the download, what is installed */
    int older;                           /* the repository has a newer one */
} pkg_t;
static pkg_t pk[MAXPKG], nw[MAXPKG];     /* the packages; what pkg is telling now, until it is done */
static int npk, nnw, row[MAXPKG], nrow;       /* row: what the list shows */

static enum { J_NONE, J_LIST, J_SEARCH, J_ACT } job;
static long pid, port;
static int me, verbose, gone, failed;    /* gone: the window was closed; failed: the repository did not answer */
static char tty[16], line[400], chosen[64];
static size_t nline;
static char act[200], doing[100], out[900], last[200];   /* the command asked for, in words, what it printed */

static ui_app *app;
static ui_widget *list, *filter, *detail, *status, *bar, *ask, *asktext, *pw;
static ui_widget *b_inst, *b_up, *b_rem, *b_all, *b_file, *b_again;
static char shown[64];

static size_t cat(char *d, size_t n, const char *s)      /* (cut at n) */
{
    size_t k = strlen(d);
    strlcpy(d + k, s, n - k);
    return strlen(d);
}
static void say(const char *a, const char *b)
{
    char t[300] = "packages: ";
    if (!verbose) return;
    cat(t, sizeof t - 1, a); cat(t, sizeof t - 1, b);
    sys_debug(t, cat(t, sizeof t, "\n"));
}
static void tell(const char *a, const char *b)
{
    char t[300] = "";
    cat(t, sizeof t, a); cat(t, sizeof t, b);
    if (strcmp(t, ui_text(status))) say("status ", t);
    ui_set_text(status, t);
}
static void size_text(char *d, size_t n, long kib)
{
    char t[24];
    if (kib < 1024) ui_fmt(t, "", kib);
    else { int k = ui_fmt(t, "", kib / 1024); t[k++] = '.'; ui_fmt(t + k, "", kib % 1024 * 10 / 1024); }
    cat(d, n, t); cat(d, n, kib < 1024 ? " KiB" : " MiB");
}

/* ---- the packages, and the rows shown */
static pkg_t *find(const char *name)      /* (added if new, in the order of names) */
{
    for (int i = 0; i < nnw; i++) if (!strcmp(nw[i].name, name)) return &nw[i];
    if (nnw == MAXPKG) return 0;
    int i = nnw++;
    while (i && strcmp(nw[i - 1].name, name) > 0) { nw[i] = nw[i - 1]; i--; }
    memset(&nw[i], 0, sizeof nw[i]);
    strlcpy(nw[i].name, name, sizeof nw[i].name);
    return &nw[i];
}
static int has(const char *s, const char *w)
{
    for (; *s; s++) {
        size_t i = 0;
        while (w[i] && s[i] && (s[i] | 32) == (w[i] | 32)) i++;
        if (!w[i]) return 1;
    }
    return !*w;
}
/* Names go in a command line: nothing but these. */
static int plain(const char *s, int path)
{
    if (!*s || *s == '-') return 0;
    for (; *s; s++)
        if (!((*s >= 'a' && *s <= 'z') || (*s >= 'A' && *s <= 'Z') || (*s >= '0' && *s <= '9') || strchr("._+-", *s) || (path && *s == '/'))) return 0;
    return 1;
}
static const char *state(const pkg_t *p) { return p->older ? "Newer version" : p->have[0] ? "Installed" : ""; }
static const char *cell(void *d, int r, int col)
{
    static char t[32];
    const pkg_t *p = &pk[row[r]];
    (void)d;
    if (col == 0) return p->name;
    if (col == 1) return p->ver[0] ? p->ver : p->have;
    if (col == 2) return state(p);
    if (col == 4) return p->sum;
    t[0] = 0;
    size_text(t, sizeof t, p->ver[0] ? p->down : p->disk);
    return t;
}
static pkg_t *picked(void) { int r = ui_value(list); return r >= 0 && r < nrow ? &pk[row[r]] : 0; }

static void buttons(void)                /* what can be done now */
{
    pkg_t *p = picked();
    int idle = job != J_ACT && !act[0], any = 0;
    char t[300] = "";
    for (int i = 0; i < npk; i++) any |= pk[i].older;
    ui_set_enabled(b_inst, idle && p && !p->have[0]);
    ui_set_enabled(b_up, idle && p && p->older);
    ui_set_enabled(b_rem, idle && p && p->have[0]);
    ui_set_enabled(b_all, idle && any);
    ui_set_enabled(b_file, idle);
    ui_set_enabled(b_again, idle && !job);
    ui_set_enabled(list, idle);
    if (p) {
        cat(t, sizeof t, p->name);
        if (p->have[0]) { cat(t, sizeof t, " "); cat(t, sizeof t, p->have); cat(t, sizeof t, " is installed ("); size_text(t, sizeof t, p->disk); cat(t, sizeof t, " on the disk)"); }
        else cat(t, sizeof t, " is not installed");
        if (p->older) { cat(t, sizeof t, "; the repository has "); cat(t, sizeof t, p->ver); }
        cat(t, sizeof t, ".");
    } else strlcpy(t, "Choose a package.", sizeof t);
    ui_set_text(detail, t);
}
static void say_chosen(void)
{
    pkg_t *p = picked();
    if (p) { say("chosen ", p->name); say("state ", p->older ? "older" : p->have[0] ? "installed" : "no"); }
}
static void rows(void)                   /* the filter's, the chosen one kept */
{
    int at = -1;
    nrow = 0;
    strlcpy(shown, ui_text(filter), sizeof shown);
    for (int i = 0; i < npk; i++)
        if (has(pk[i].name, shown) || has(pk[i].sum, shown)) { if (!strcmp(pk[i].name, chosen)) at = nrow; row[nrow++] = i; }
    ui_list_model(list, nrow, cell, 0);
    ui_set_value(list, at);
    ui_dirty(list);
    say_chosen();
    buttons();
}
static void take(void) { memcpy(pk, nw, sizeof pk); npk = nnw; rows(); }
static void choose(ui_widget *w, void *d)
{
    pkg_t *p = picked();
    (void)w; (void)d;
    strlcpy(chosen, p ? p->name : "", sizeof chosen);
    say_chosen();
    buttons();
}

/* ---- running pkg, its terminal ours */
static void refresh(void);
static void started(int j, long r)
{
    nline = 0; out[0] = last[0] = 0;
    pid = r; job = j;
}
static void read_pkg(int j, const char *args)            /* as the user */
{
    mk_spawn_t o = { .flags = SPAWN_CONSOLE };
    strlcpy(o.console, tty, sizeof o.console);
    long r = spawn_file("/bin/pkg", args, -1, -1, &o);
    if (r < 0) { job = J_NONE; pid = 0; tell("Cannot start /bin/pkg.", ""); }
    else started(j, r);
    buttons();
}
static void refresh(void)
{
    nnw = failed = 0;
    read_pkg(J_LIST, "pkg list");
}
static void asking(int on)
{
    ui_set_text(pw, "");
    ui_set_visible(ask, on);
    if (on) { ui_focus(pw); say("asks ", doing); }
    else { act[0] = 0; ui_focus(list); }
    buttons();
}
static void run_act(const char *password)                /* act, as root */
{
    long r;
    tell(password ? "Checking the password..." : "Starting...", "");
    ui_flush(app);
    if (password) {
        char req[400], *p = req;
        p += strlcpy(p, "root", 8) + 1;
        size_t n = strlen(password);
        if (n > 127) n = 127;
        memcpy(p, password, n); p[n] = 0; p += n + 1;
        p += strlcpy(p, tty, 16) + 1;
        p += strlcpy(p, act, sizeof act) + 1;
        static long auth;
        msg_t m = { .w = { AUTH_LOGIN }, .sbuf = req, .slen = (size_t)(p - req) };
        r = call_named(&auth, "auth", &m, 0);
        if (r >= 0) r = (long)m.w[0];
        wipe(req, sizeof req);
    } else {
        mk_spawn_t o = { .flags = SPAWN_CONSOLE };
        strlcpy(o.console, tty, sizeof o.console);
        r = spawn_file("/bin/pkg", act, -1, -1, &o);
    }
    if (r == -EACCES) { tell("That is not root's password.", ""); ui_set_text(pw, ""); ui_focus(pw); return; }
    if (r < 0) { asking(0); tell("Cannot start pkg as root.", ""); return; }
    started(J_ACT, r);
    asking(0);
    ui_set_value(bar, 0); ui_set_visible(bar, 1);
    tell(doing, "...");
    buttons();
}
static void confirmed(ui_widget *w, void *d) { (void)d; if (ui_value(w)) run_act(0); else asking(0); }
static void want(const char *verb, const char *what, const char *words, const char *more)
{
    if (job == J_ACT || act[0]) return;
    strlcpy(act, "pkg -p ", sizeof act); cat(act, sizeof act, verb);
    if (what[0]) { cat(act, sizeof act, " "); cat(act, sizeof act, what); }
    strlcpy(doing, words, sizeof doing); cat(doing, sizeof doing, what);
    char t[300] = "";
    cat(t, sizeof t, me ? "To " : ""); cat(t, sizeof t, verb); cat(t, sizeof t, " ");
    cat(t, sizeof t, what[0] ? what : "every package"); cat(t, sizeof t, more);
    if (!me) {
        if (!strcmp(verb, "remove")) { t[0] = 'R'; cat(t, sizeof t, "?"); buttons(); ui_confirm(app, "Remove a package", t, confirmed, 0); }
        else run_act(0);
        return;
    }
    cat(t, sizeof t, ", type root's password:");
    ui_set_text(asktext, t);
    tell("", "");
    asking(1);
}
static void install(ui_widget *w, void *d)
{
    pkg_t *p = picked();
    char t[60] = " (";
    (void)w; (void)d;
    if (!p || p->have[0]) return;
    size_text(t, sizeof t, p->down); cat(t, sizeof t, " to download)");
    want("install", p->name, "Installing ", t);
}
static void upgrade(ui_widget *w, void *d) { pkg_t *p = picked(); (void)w; (void)d; if (p && p->older) want("upgrade", p->name, "Upgrading ", ""); }
static void upgrade_all(ui_widget *w, void *d) { (void)w; (void)d; want("upgrade", "", "Upgrading every package", ""); }
static void removing(ui_widget *w, void *d) { pkg_t *p = picked(); (void)w; (void)d; if (p && p->have[0]) want("remove", p->name, "Removing ", ""); }
static void opened(ui_widget *w, void *d) { pkg_t *p = picked(); if (p && !p->have[0]) install(w, d); else if (p && p->older) upgrade(w, d); }
static void file_done(ui_widget *w, void *d)
{
    (void)d;
    if (!ui_value(w)) return;
    const char *f = ui_text(w);
    if (f[0] != '/' || !plain(f, 1) || strlen(f) > 150) { ui_message(app, "Install from a file", "Its path must be short, with only letters, digits and . _ + - in it: copy or rename the file."); return; }
    want("install", f, "Installing ", "");
}
static void from_file(ui_widget *w, void *d) { (void)w; (void)d; ui_file_dialog(app, 0, 0, 0, file_done, 0); }
static void again(ui_widget *w, void *d) { (void)w; (void)d; if (job) return; tell("Reading the repository...", ""); refresh(); }
static void answer(ui_widget *w, void *d)
{
    char t[128];
    (void)w; (void)d;
    if (!act[0] || job == J_ACT) return;
    strlcpy(t, ui_text(pw), sizeof t);
    ui_set_text(pw, "");
    run_act(t);
    wipe(t, sizeof t);
}
static void never(ui_widget *w, void *d) { (void)w; (void)d; asking(0); tell("Nothing changed.", ""); }
static void quit(ui_widget *w, void *d) { (void)w; (void)d; ui_quit(app, 0); }

/* ---- what pkg prints */
static char *word(char **p)
{
    while (**p == ' ') (*p)++;
    char *w = *p;
    while (**p && **p != ' ') (*p)++;
    if (**p) *(*p)++ = 0;
    return w;
}
static void got(char *s)                 /* a line of it */
{
    if (!memcmp(s, "pkg: ", 5)) {
        s += 5;
        strlcpy(last, s, sizeof last);
        cat(out, sizeof out, s); cat(out, sizeof out, "\n");
        if (job == J_ACT) tell(s, "");
        else failed = 1;
        return;
    }
    if (job == J_ACT) {
        if (!memcmp(s, "progress ", 9)) {
            char t[16];
            int v = (int)strnum(s + 9);
            ui_set_value(bar, v);
            strlcpy(t + ui_fmt(t, ": ", v / 10), "%", 2);
            char u[140];
            strlcpy(u, doing, sizeof u); cat(u, sizeof u, t);
            ui_set_text(status, u);
        }
        return;
    }
    /* "NAME VERSION SIZE KiB" and, from search, "  SUMMARY [installed]" */
    char *name = word(&s), *ver = word(&s);
    long k = strnum(word(&s));
    if (strcmp(word(&s), "KiB") || !plain(name, 0)) return;
    pkg_t *p = find(name);
    if (!p) return;
    if (job == J_LIST) { strlcpy(p->have, ver, sizeof p->have); p->disk = k; return; }
    while (*s == ' ') s++;
    char *e = s + strlen(s);
    static const char *const tag[] = { " [installed]", " [older one installed]" };
    for (int i = 0; i < 2; i++) {
        size_t n = strlen(tag[i]);
        if ((size_t)(e - s) >= n && !strcmp(e - n, tag[i])) { e[-(long)n] = 0; p->older = i; break; }
    }
    strlcpy(p->ver, ver, sizeof p->ver);
    strlcpy(p->sum, s, sizeof p->sum);
    p->down = k;
}
static void printed(const char *s, size_t n)
{
    for (; n--; s++)
        if (*s == '\n') { line[nline] = 0; nline = 0; got(line); }
        else if (nline < sizeof line - 1) line[nline++] = *s;
}
static void ended(int st)
{
    int was = job;
    char t[60];
    if (nline) { line[nline] = 0; nline = 0; got(line); }
    job = J_NONE; pid = 0;
    if (was == J_LIST) { if (!npk) take(); read_pkg(J_SEARCH, "pkg search"); return; }
    if (was == J_SEARCH) {
        take();
        if (strcmp(ui_text(status), "Reading the repository...")) ;   /* (what was done just before stays) */
        else if (failed) tell("The repository cannot be read: ", last);
        else { ui_fmt(t, "Packages: ", npk); tell(t, "."); }
        ui_fmt(t, "", npk);
        say(failed ? "ready, no repository " : "ready ", t);
        return;
    }
    ui_set_visible(bar, 0);
    if (st) {
        tell(doing, ": it failed.");
        ui_message(app, "It failed", out[0] ? out : "pkg ended without saying why.");
    } else tell(last[0] ? last : "Done.", "");
    say(st ? "failed " : "done ", last);
    refresh();
}

/* ---- the window's input: a thread waits, the main one handles it */
static void input(void *arg)
{
    ui_event ev[64];
    (void)arg;
    for (int n = 1; n >= 0; ) {
        n = ui_wait(app, ev, 64);
        msg_t m = { .w = { INPUT, (uint64_t)ev, (uint64_t)(int64_t)n } };
        if (ipc_call(port, &m) < 0 || m.w[0]) break;
    }
    sys_thread_exit();
}
static void where(const char *name, ui_widget *w)        /* (the test clicks there) */
{
    char t[80];
    int x, y, ww, hh;
    strlcpy(t, name, sizeof t);
    ui_bounds(w, &x, &y, &ww, &hh);
    int n = ui_fmt(t, name, x + (w == list ? 60 : ww / 2));
    ui_fmt(t + n, " ", w == list ? y : y + hh / 2);
    say("at ", t);
}
static void build(void)
{
    ui_widget *root = ui_root(app), *col = ui_box(root, UI_COL, 10, 14), *r = ui_box(col, UI_ROW, 8, 0);
    ui_set_stretch(col, 1);
    b_inst = ui_button(r, "Install", install, 0);
    b_up = ui_button(r, "Upgrade", upgrade, 0);
    b_rem = ui_button(r, "Remove", removing, 0);
    b_all = ui_button(r, "Upgrade all", upgrade_all, 0);
    ui_set_stretch(ui_box(r, UI_ROW, 0, 0), 1);
    b_file = ui_button(r, "From a file...", from_file, 0);
    b_again = ui_button(r, "Refresh", again, 0);
    r = ui_box(col, UI_ROW, 8, 0);
    ui_label(r, "Find:");
    filter = ui_field(r, "", 0, 0);
    ui_set_stretch(filter, 1);
    static const char *const titles[] = { "Package", "Version", "State", "Size", "What it is" };
    static const int widths[] = { 13, 13, 15, 10, 0 };
    list = ui_list(col, 5, titles, opened, 0);
    ui_list_widths(list, widths);
    ui_list_on_select(list, choose, 0);
    ui_set_stretch(list, 1);
    detail = ui_label(col, "");
    ask = ui_box(col, UI_COL, 8, 0);
    asktext = ui_label(ask, "");
    r = ui_box(ask, UI_ROW, 8, 0);
    pw = ui_field(r, "", answer, 0);
    ui_field_hide(pw, 1);
    ui_set_stretch(pw, 1);
    ui_button(r, "Cancel", never, 0);
    ui_button(r, "OK", answer, 0);
    ui_set_visible(ask, 0);
    bar = ui_progress(col);
    ui_set_visible(bar, 0);
    status = ui_label(col, "");
    ui_widget *m = ui_menu(app, 0, "Packages");
    ui_item(m, "Install", 0, install, 0);
    ui_item(m, "Upgrade", 0, upgrade, 0);
    ui_item(m, "Remove", 0, removing, 0);
    ui_item(m, "Refresh", UI_CTRL('r'), again, 0);
    ui_separator(m);
    ui_item(m, "Quit", UI_CTRL('q'), quit, 0);
    ui_set_menu(list, m);
}

int main(int argc, char **argv)
{
    static char buf[4096];
    mk_ident_t id;
    mk_info_t in;
    verbose = argc > 1 && !strcmp(argv[1], "-v");
    sys_ident(0, &id);
    sys_info(&in);
    me = id.uid;
    ui_fmt(tty, "pkgs", id.pid ? id.pid : in.self_pid);
    if ((port = port_create(tty)) < 0) { printf("packages: no port (error %ld)\n", -port); return 1; }
    if (!(app = ui_app_new("Packages"))) { printf("packages: no desktop\n"); return 1; }
    sys_child_port(port);
    build();
    tell("Reading the repository...", "");
    refresh();
    if (thread_start(input, 0, 16384) < 0) return 1;
    for (int px = -1, py = -1; ; ) {
        if (!gone) {
            if (strcmp(shown, ui_text(filter))) { rows(); char t[16]; ui_fmt(t, "", nrow); say("rows ", t); }
            ui_flush(app);
            int x, y, w, h;
            ui_bounds(verbose ? list : status, &x, &y, &w, &h);
            if (verbose && (x != px || y + h != py)) {    /* (moved) */
                px = x; py = y + h;
                where("install ", b_inst); where("upgrade ", b_up); where("remove ", b_rem); where("all ", b_all); where("file ", b_file);
                where("refresh ", b_again); where("filter ", filter); where("list ", list);
            }
        }
        if (ui_done(app) && !gone) { gone = 1; ui_app_close(app); }
        if (gone && job != J_ACT) return 0;
        msg_t m = { .rbuf = buf, .rlen = sizeof buf };
        long from = ipc_recv(port, &m);
        if (from < 0) continue;
        if (!from) {
            int st;
            long p;
            while ((p = sys_wait(-1, &st, WAIT_NOHANG)) > 0) if (p == pid) ended(st);
            continue;
        }
        if (m.pid == in.self_pid && m.w[0] == INPUT) {
            int n = (int)(int64_t)m.w[2];
            if (n < 0) { gone = 1; reply_val(from, 1); continue; }
            if (!gone) ui_dispatch(app, (const ui_event *)m.w[1], n);
            reply_val(from, gone);
        } else if (m.w[0] == CON_WRITE && (!m.uid || m.uid == me)) {
            reply_val(from, (long)m.rlen);
            if (pid) printed(buf, m.rlen < sizeof buf ? m.rlen : sizeof buf);
        } else reply_val(from, m.w[0] == CON_ECHO || m.w[0] == CON_FG ? 0 : m.w[0] == CON_READ ? -EIO : -ENOSYS);
    }
}
