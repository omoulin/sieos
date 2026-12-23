/*
 * sh - The SIEOS shell. Built-in commands for the system and the files;
 * any other word is a program: /bin/NAME (or a path with a '/') is read
 * from the disk, started, and waited for. "sh -c LINE" runs one line and
 * ends with its status (make runs its recipes so).
 *
 * Jobs: at the prompt, each program starts in a process group of its own
 * (SPAWN_PGROUP), its children with it, and the terminal is told which one
 * runs (CON_FG): Ctrl-C sends SIGINT to that group. Otherwise the shell's
 * own group is the terminal's (a session's shell leads one: auth): Ctrl-C
 * then ends a built-in command (sleep) or the typed line, and the shell
 * carries on (it catches SIGINT). "sh -c" keeps its programs in its own
 * group: Ctrl-C reaches them through the job it is part of.
 *
 * Part of SIEOS. (c) Olivier Moulin. SPDX-License-Identifier: GPL-3.0-only
 */
#include "mk.h"

static char io[16384];          /* file contents pass through here */

static const char *errstr(long e)
{
    switch (-e) {
    case EPERM: return "not allowed";             case ENOENT: return "no such file or directory";
    case EIO: return "input/output error";        case EBADF: return "bad handle";
    case EACCES: return "permission denied";      case EEXIST: return "already exists";
    case ENOTDIR: return "not a directory";       case EISDIR: return "is a directory";
    case EINVAL: return "invalid argument";       case ENOSPC: return "disk full";
    case ENAMETOOLONG: return "name too long";    case ENOTEMPTY: return "directory not empty";
    case ELOOP: return "too many symbolic links"; case EBUSY: return "busy";
    case 61: return "no such attribute";          case ENOMEM: return "out of memory";
    case EROFS: return "read only (a snapshot)";  case EXDEV: return "not across volumes";
    case EINTR: return "interrupted";             case ENOSYS: return "not supported";
    }
    return "error";
}
static int err(const char *what, long e) { if (e < 0) printf("%s: %s\n", what, errstr(e)); return e < 0; }

/* ---- System */
static int cmd_help(int, char **);
static int cmd_clear(int ac, char **av) { (void)ac; (void)av; printf("\033[H\033[J"); return 0; }

static int cmd_ps(int ac, char **av)
{
    static const char *st[] = { "free", "ready", "run", "send", "recv", "reply", "lookup", "dead", "sleep", "wait" };
    static mk_task_t t[32];
    (void)ac; (void)av;
    printf("  PID PPID  UID  CPU THR  STATE      MEM  NAME\n");
    long n;
    int after = 0;
    do {                                          /* 32 processes at a time, any number of them */
        n = sys_tasks(t, 32, after);
        for (long i = 0; i < n; i++)
            printf("%5d %4d %4d %4d %3d  %-6s %5lu K  %s\n", t[i].pid, t[i].ppid, t[i].uid, t[i].cpu,
                   t[i].threads, st[t[i].state], t[i].pages * 4, t[i].name);
        if (n > 0) after = t[n - 1].pid;
    } while (n == 32);
    return err("ps", n);
}

static int cmd_mem(int ac, char **av)
{
    mk_info_t in;
    (void)ac; (void)av;
    sys_info(&in);
    printf("memory: %lu KiB total, %lu KiB used, %lu KiB free\n", in.pages_total * 4,
           (in.pages_total - in.pages_free) * 4, in.pages_free * 4);
    printf("processes: %d, threads: %d, processors: %d\n", in.nprocs, in.nthreads, in.ncpus);
    return 0;
}

static int cmd_uptime(int ac, char **av)
{
    mk_info_t in;
    (void)ac; (void)av;
    sys_info(&in);
    uint64_t s = in.uptime_ns / 1000000000;
    printf("up %lu:%02lu:%02lu.%03lu, %d CPUs\n", s / 3600, s / 60 % 60, s % 60,
           in.uptime_ns / 1000000 % 1000, in.ncpus);
    return 0;
}

/* sleep SECONDS (decimals allowed: "sleep 0.25") */
static int cmd_sleep(int ac, char **av)
{
    uint64_t ns = 0, unit = 1000000000;
    if (ac < 2) return err("sleep", -EINVAL);
    const char *p = av[1];
    for (; *p >= '0' && *p <= '9'; p++) ns = ns * 10 + (uint64_t)(*p - '0') * unit;
    if (*p == '.') for (p++; *p >= '0' && *p <= '9' && unit > 1; p++) ns += (uint64_t)(*p - '0') * (unit /= 10);
    long r = sys_sleep(ns);
    return r == -EINTR ? 128 + SIGINT : err("sleep", r);   /* (Ctrl-C: "^C" shown) */
}

/* poweroff, reboot, suspend: the files committed first (power(): through
 * the ACPI server, which tells the firmware), so nothing written is lost. */
static int cmd_power(int ac, char **av)                /* (suspend N: woken by the clock after N s too) */
{
    int n = 0;
    for (const char *p = ac > 1 ? av[1] : ""; *p >= '0' && *p <= '9' && n < 3600; p++) n = n * 10 + *p - '0';
    return err(av[0], power(av[0][0] == 'r' ? POWER_RESTART : av[0][0] == 's' ? POWER_SLEEP | n << 8 : POWER_OFF));
}
static int cmd_battery(int ac, char **av)              /* the ACPI server's status */
{
    (void)ac;
    acpi_status_t s;
    long p = port_find("acpi");
    msg_t m = { .w = { ACPI_STATUS }, .rbuf = &s, .rlen = sizeof s };
    if (p <= 0 || ipc_call(p, &m) < 0) return err(av[0], -ENOENT);
    const char *u = s.flags & ACPI_MWH ? "W" : "A";
    if (!(s.flags & ACPI_BAT)) printf("no battery");
    else {
        printf("battery %d%%, %s", s.percent, s.flags & ACPI_CHARGING ? "charging" : s.flags & ACPI_AC ? "not charging" : "discharging");
        if (s.minutes >= 0) printf(", %d:%02d %s", s.minutes / 60, s.minutes % 60, s.flags & ACPI_CHARGING ? "to full" : "left");
        printf(" (%u of %u m%sh, design %u; %d m%s, %u mV)", s.now, s.full, u, s.design, s.rate, u, s.mv);
    }
    printf("; AC %s", s.flags & ACPI_AC ? "on" : "off");
    if (s.flags & ACPI_LID) printf("; lid %s", s.flags & ACPI_LID_CLOSED ? "closed" : "open");
    if (s.wakes) printf("; woken %u times", s.wakes);
    printf("\n");
    return 0;
}

/* ---- Who am I. The kernel knows the numbers (SYS_IDENT); the names are
 * in /etc/users and /etc/groups. */
static mk_ident_t me;
static acct_user_t user;
static int cmd_whoami(int ac, char **av) { (void)ac; (void)av; printf("%s\n", user.name); return 0; }
static int cmd_id(int ac, char **av)
{
    char b[32];
    (void)ac; (void)av;
    printf("uid=%d(%s) gid=%d(%s) groups=", me.uid, user.name, me.gid, acct_group_name(me.gid, b, sizeof b));
    for (int i = 0; i < me.groups.n; i++) printf("%s%d(%s)", i ? "," : "", me.groups.g[i], acct_group_name(me.groups.g[i], b, sizeof b));
    printf("\n");
    return 0;
}
static int cmd_groups(int ac, char **av)
{
    char b[32];
    (void)ac; (void)av;
    printf("%s", acct_group_name(me.gid, b, sizeof b));
    for (int i = 0; i < me.groups.n; i++) printf(" %s", acct_group_name(me.groups.g[i], b, sizeof b));
    printf("\n");
    return 0;
}
static int cmd_logout(int ac, char **av) { (void)ac; (void)av; sys_exit(0); }

/* Signals by name, for kill and for what ended a program. */
static const char *signames[NSIG] = { [SIGHUP] = "HUP", [SIGINT] = "INT", [SIGKILL] = "KILL", [SIGUSR1] = "USR1",
                                      [SIGUSR2] = "USR2", [SIGTERM] = "TERM" };
static const char *sigwhy(int sig)
{
    return sig == SIGKILL ? "killed" : sig == SIGTERM ? "terminated" : sig == SIGINT ? "interrupted" :
           sig == SIGHUP ? "hung up" : "ended by a signal";
}

/* kill [-INT|-TERM|-KILL|-HUP|-N] PID...: SIGTERM unless said */
static int cmd_kill(int ac, char **av)
{
    int sig = SIGTERM, i = 1, bad = 0;
    if (i < ac && av[i][0] == '-') {
        const char *s = av[i++] + 1;
        sig = s[0] >= '0' && s[0] <= '9' ? (int)strnum(s) : 0;
        for (int k = 1; k < NSIG && !sig; k++) if (signames[k] && !strcmp(s, signames[k])) sig = k;
        if (sig <= 0 || sig >= NSIG) return err(av[i - 1], -EINVAL);
    }
    if (i == ac) return err("kill", -EINVAL);
    for (; i < ac; i++) { long pid = strnum(av[i]); bad |= err(av[i], pid > 0 ? kill((int)pid, sig) : -EINVAL); }
    return bad;
}

/* ---- Files */
static int cmd_pwd(int ac, char **av) { (void)ac; (void)av; printf("%s\n", fs_getcwd()); return 0; }
static int cmd_cd(int ac, char **av)  { return err("cd", fs_chdir(ac > 1 ? av[1] : user.home)); }

/* "drwxr-xr-x", and "2026-10-09 15:42" from ns since 1970 (UTC). */
static void mode_str(uint32_t m, char *s)
{
    uint32_t t = m & SIEFS_IFMT;
    s[0] = t == SIEFS_IFDIR ? 'd' : t == SIEFS_IFLNK ? 'l' : '-';
    for (int i = 0; i < 9; i++) s[1 + i] = m >> (8 - i) & 1 ? "rwxrwxrwx"[i] : '-';
    if (m & 01000) s[9] = s[9] == 'x' ? 't' : 'T';
    s[10] = 0;
}
static void ls_one(const char *path, const char *name, int lng)
{
    siefs_stat_t st;
    if (!lng) { printf("%s\n", name); return; }
    if (err(name, fs_stat(path, &st, 1))) return;
    char m[11], d[20], link[256] = "";
    mode_str(st.mode, m);
    date_str(st.mtime, d);
    if ((st.mode & SIEFS_IFMT) == SIEFS_IFLNK) {
        long n = fs_readlink(path, link + 4, sizeof link - 5);
        if (n >= 0) { memcpy(link, " -> ", 4); link[4 + n] = 0; }
    }
    printf("%s %2u %4u %4u %8lu %s %s%s\n", m, st.nlink, st.uid, st.gid, st.size, d, name, link);
}

static int cmd_ls(int ac, char **av)
{
    int lng = 0, i = 1, bad = 0;
    if (i < ac && !strcmp(av[i], "-l")) { lng = 1; i++; }
    char *one[] = { ".", 0 };
    char **paths = i < ac ? av + i : one;
    for (; *paths; paths++) {
        siefs_stat_t st;
        if (err(*paths, fs_stat(*paths, &st, 0))) { bad = 1; continue; }
        if ((st.mode & SIEFS_IFMT) != SIEFS_IFDIR) { ls_one(*paths, *paths, lng); continue; }
        long h = fs_open(*paths, FS_RDONLY | FS_DIRECTORY, 0), n;
        if (err(*paths, h)) { bad = 1; continue; }
        uint64_t cur = 0, ino;
        int type;
        char name[256], full[FS_PATH + 256];
        while ((n = fs_readdir(h, &cur, io, sizeof io)) > 0)
            for (const char *p = io; fs_dirent(&p, io + n, &ino, &type, name); ) {
                if (name[0] == '.' && (!name[1] || (name[1] == '.' && !name[2]))) continue;
                if (lng) { size_t k = strlcpy(full, *paths, FS_PATH); full[k] = '/'; strlcpy(full + k + 1, name, 256); }
                ls_one(full, name, lng);
            }
        fs_close(h);
        bad |= err(*paths, n);
    }
    return bad;
}

static int cmd_cat(int ac, char **av)
{
    int bad = 0;
    for (int i = 1; i < ac; i++) {
        long h = fs_open(av[i], FS_RDONLY, 0), n;
        if (err(av[i], h)) { bad = 1; continue; }
        for (uint64_t off = 0; (n = fs_read(h, off, io, sizeof io)) > 0; off += n) con_write(io, n);
        fs_close(h);
        bad |= err(av[i], n);
    }
    return bad;
}

/* echo WORDS [> FILE | >> FILE] */
static int cmd_echo(int ac, char **av)
{
    const char *file = 0;
    int append = 0, n = 0;
    for (int i = 1; i < ac; i++) {
        if (av[i][0] != '>') continue;
        append = av[i][1] == '>';
        file = av[i] + 1 + append;
        if (!*file) file = i + 1 < ac ? av[i + 1] : 0;
        ac = i;
        if (!file) return err("echo", -EINVAL);
    }
    for (int i = 1; i < ac && n < (int)sizeof io - 2; i++) {
        n += strlcpy(io + n, av[i], sizeof io - n - 1);
        io[n++] = i < ac - 1 ? ' ' : '\n';
    }
    if (ac == 1) io[n++] = '\n';
    if (!file) return con_write(io, n) < 0;
    long h = fs_open(file, FS_WRONLY | FS_CREAT | (append ? FS_APPEND : FS_TRUNC), 0644);
    if (err(file, h)) return 1;
    long r = fs_write(h, 0, io, n);
    fs_close(h);
    return err(file, r);
}

/* The commands that call one file function per argument. */
static int cmd_simple(int ac, char **av)
{
    const char *c = av[0];
    long r = -EINVAL;
    long (*each)(const char *) = !strcmp(c, "rmdir") ? fs_rmdir : !strcmp(c, "rm") ? fs_unlink : 0;
    if (!strcmp(c, "rm") && ac > 1 && !strcmp(av[1], "-f")) {     /* -f: missing files are fine */
        for (int i = 2; i < ac; i++) if ((r = fs_unlink(av[i])) != -ENOENT && err(av[i], r)) return 1;
        return 0;
    }
    if (!strcmp(c, "touch")) {                          /* a new empty file, or a file's time now */
        for (int i = 1; i < ac; i++) {
            siefs_stat_t st;
            long h = fs_open(av[i], FS_WRONLY | FS_CREAT, 0644);
            if (err(av[i], h)) return 1;
            r = fs_fstat(h, &st);
            if (!r) r = fs_truncate(h, st.size);    /* (the same size: only the time changes) */
            fs_close(h);
            if (err(av[i], r)) return 1;
        }
        return ac < 2 && err(c, -EINVAL);
    }
    if (!strcmp(c, "mkdir")) { for (int i = 1; i < ac; i++) if (err(av[i], fs_mkdir(av[i], 0755))) return 1; return ac < 2 && err(c, r); }
    if (each) { for (int i = 1; i < ac; i++) if (err(av[i], each(av[i]))) return 1; return ac < 2 && err(c, r); }
    if (!strcmp(c, "mv") && ac == 3) r = fs_rename(av[1], av[2]);
    if (!strcmp(c, "ln") && ac == 3) r = fs_link(av[1], av[2]);
    if (!strcmp(c, "ln") && ac == 4 && !strcmp(av[1], "-s")) r = fs_symlink(av[2], av[3]);
    if (!strcmp(c, "chmod") && ac == 3) {
        int m = 0;
        for (const char *p = av[1]; *p >= '0' && *p <= '7'; p++) m = m * 8 + *p - '0';
        r = fs_chmod(av[2], m);
    }
    if (!strcmp(c, "chown") && ac == 3) {               /* chown UID[:GID] PATH */
        int u = 0, g = -1;
        const char *p = av[1];
        for (; *p >= '0' && *p <= '9'; p++) u = u * 10 + *p - '0';
        if (*p == ':') for (g = 0, p++; *p >= '0' && *p <= '9'; p++) g = g * 10 + *p - '0';
        r = fs_chown(av[2], u, g < 0 ? u : g);
    }
    if (!strcmp(c, "sync")) r = fs_sync();
    return err(c, r);
}

/* cp FROM TO, or cp FILE... DIR */
static int cp_one(const char *from, const char *to)
{
    siefs_stat_t st;
    char path[FS_PATH];
    long h = fs_open(from, FS_RDONLY, 0), o, n = 0;
    if (err(from, h)) return 1;
    if (!fs_stat(to, &st, 0) && (st.mode & SIEFS_IFMT) == SIEFS_IFDIR) {   /* into the folder, same name */
        const char *b = from + strlen(from);
        while (b > from && b[-1] != '/') b--;
        size_t k = strlcpy(path, to, sizeof path);
        if (k + 1 + strlen(b) >= sizeof path) { fs_close(h); return err(to, -ENAMETOOLONG); }
        path[k] = '/';
        strlcpy(path + k + 1, b, sizeof path - k - 1);
        to = path;
    }
    if (fs_fstat(h, &st) || (o = fs_open(to, FS_WRONLY | FS_CREAT | FS_TRUNC, st.mode & 0777)) < 0) {
        fs_close(h);
        return err(to, -EACCES);
    }
    uint64_t off = 0;
    while ((n = fs_read(h, off, io, sizeof io)) > 0 && (n = fs_write(o, off, io, n)) > 0) off += n;
    fs_close(h);
    fs_close(o);
    return err(to, n);
}
static int cmd_cp(int ac, char **av)
{
    int bad = 0;
    if (ac < 3) return err("cp", -EINVAL);
    for (int i = 1; i < ac - 1; i++) bad |= cp_one(av[i], av[ac - 1]);
    return bad;
}

static int cmd_stat(int ac, char **av)
{
    for (int i = 1; i < ac; i++) {
        siefs_stat_t st;
        if (err(av[i], fs_stat(av[i], &st, 1))) return 1;
        char m[11], d[3][20];
        mode_str(st.mode, m);
        date_str(st.mtime, d[0]); date_str(st.ctime, d[1]); date_str(st.btime, d[2]);
        printf("%s: object %lu, %s, %lu bytes in %lu blocks, %u links, owner %u:%u\n"
               "  modified %s, changed %s, created %s\n",
               av[i], st.ino, m, st.size, st.blocks, st.nlink, st.uid, st.gid, d[0], d[1], d[2]);
    }
    return 0;
}

static int cmd_df(int ac, char **av)
{
    siefs_statfs_t s;
    (void)ac; (void)av;
    if (err("df", fs_statfs(&s))) return 1;
    printf("\"%s\": %lu KiB, %lu KiB free (+%lu KiB after the next commits), %lu objects\n",
           s.label, s.blocks * 4, s.free * 4, s.pending * 4, s.inodes);
    return 0;
}

/* ---- Attributes (tags): the base of Atlas's islands.
 *   tag FILE KEY=VALUE   tags FILE   untag FILE KEY   find KEY=VALUE */
static int cmd_tag(int ac, char **av)
{
    char *eq = ac == 3 ? strchr(av[2], '=') : 0;
    if (!eq) return err("tag", -EINVAL);
    *eq = 0;
    return err(av[1], fs_setxattr(av[1], av[2], eq + 1, strlen(eq + 1)));
}
static int cmd_tags(int ac, char **av)
{
    static char names[4096];
    if (ac != 2) return err("tags", -EINVAL);
    long n = fs_listxattr(av[1], names, sizeof names);
    if (err(av[1], n)) return 1;
    for (char *p = names; p < names + n; p += strlen(p) + 1) {
        long v = fs_getxattr(av[1], p, io, sizeof io - 1);
        if (v >= 0) { io[v] = 0; printf("%s=%s\n", p, io); }
    }
    return 0;
}
static int cmd_untag(int ac, char **av) { return ac == 3 ? err(av[1], fs_rmxattr(av[1], av[2])) : err("untag", -EINVAL); }
static int cmd_find(int ac, char **av)
{
    char *eq = ac == 2 ? strchr(av[1], '=') : 0;
    if (!eq) return err("find", -EINVAL);
    *eq = 0;
    uint64_t cur = 0;
    long n;
    do {
        if (err("find", n = fs_find(av[1], eq + 1, &cur, io, sizeof io))) return 1;
        for (char *p = io; p < io + n; p += strlen(p) + 1) printf("%s\n", p);
    } while (cur);
    return 0;
}

/* snap: the snapshots of a path's volume (docs/siefs.md): list, take,
 * delete, restore. The file server also takes one of each volume hourly. */
static int cmd_snap(int ac, char **av)
{
    const char *op = ac > 1 ? av[1] : "list";
    if (!strcmp(op, "list")) {
        const char *path = ac > 2 ? av[2] : ".";
        uint64_t cur = 0;
        int n = 0;
        do {
            long r = fs_snaplist(path, &cur, io, sizeof io);
            if (err("snap", r)) return 1;
            for (long p = 0; p + 9 <= r; n++) {
                int64_t t;
                char d[20], nm[64];
                int l = (uint8_t)io[p + 8] < 63 ? (uint8_t)io[p + 8] : 63;
                memcpy(&t, io + p, 8);
                memcpy(nm, io + p + 9, l); nm[l] = 0;
                date_str(t, d);
                printf("%s  %s\n", d, nm);
                p += 9 + (uint8_t)io[p + 8];
            }
        } while (cur);
        if (!n) printf("no snapshots of this volume yet (snap take NAME)\n");
        return 0;
    }
    int k = !strcmp(op, "take") ? SNAP_TAKE : !strcmp(op, "delete") ? SNAP_DELETE : !strcmp(op, "restore") ? SNAP_RESTORE : 0;
    if (!k || ac < 3) { printf("usage: snap [list [PATH]] | take|delete|restore NAME [PATH]\n"); return 1; }
    if (err(av[2], fs_snap(ac > 3 ? av[3] : ".", k, av[2]))) return 1;
    printf("snapshot %s %s\n", av[2], k == SNAP_TAKE ? "taken" : k == SNAP_DELETE ? "deleted" : "restored");
    return 0;
}

static const struct { const char *name, *help; int (*run)(int, char **); } cmds[] = {
    { "help",   "this list",                                cmd_help },
    { "ls",     "[-l] [PATH...]  list a directory",         cmd_ls },
    { "cd",     "[DIR]  change directory",                  cmd_cd },
    { "pwd",    "show the current directory",               cmd_pwd },
    { "cat",    "FILE...  show files",                      cmd_cat },
    { "echo",   "WORDS [> FILE | >> FILE]  print or write", cmd_echo },
    { "mkdir",  "DIR...",                                   cmd_simple },
    { "rmdir",  "DIR...",                                   cmd_simple },
    { "rm",     "[-f] FILE...  (-f: missing ones too)",     cmd_simple },
    { "cp",     "FROM TO, or FILE... DIR  copy files",      cmd_cp },
    { "touch",  "FILE...  create, or set the time to now",  cmd_simple },
    { "mv",     "FROM TO  rename or move",                  cmd_simple },
    { "ln",     "[-s] FROM TO  link (-s: symbolic)",        cmd_simple },
    { "chmod",  "MODE PATH  (octal: 644)",                  cmd_simple },
    { "chown",  "UID[:GID] PATH  (root only)",              cmd_simple },
    { "stat",   "PATH...  details",                         cmd_stat },
    { "df",     "disk space",                               cmd_df },
    { "sync",   "write everything to the disk now",         cmd_simple },
    { "tag",    "FILE KEY=VALUE  set an attribute",         cmd_tag },
    { "tags",   "FILE  list its attributes",                cmd_tags },
    { "untag",  "FILE KEY  remove an attribute",            cmd_untag },
    { "find",   "KEY=VALUE  files with this attribute",     cmd_find },
    { "snap",   "[list [PATH]] | take|delete|restore NAME [PATH]  snapshots", cmd_snap },
    { "ps",     "the running programs",                     cmd_ps },
    { "kill",   "[-INT|-TERM|-KILL|-HUP] PID...  end programs (yours; root: any)", cmd_kill },
    { "mem",    "memory, processes, CPUs",                  cmd_mem },
    { "uptime", "time since start",                         cmd_uptime },
    { "battery", "battery, AC and lid (laptops)",           cmd_battery },
    { "sleep",  "SECONDS  wait (0.5 allowed)",              cmd_sleep },
    { "clear",  "clear the screen",                         cmd_clear },
    { "whoami", "your user name",                           cmd_whoami },
    { "id",     "your user and group numbers",              cmd_id },
    { "groups", "the groups you belong to",                 cmd_groups },
    { "logout", "end this session (also: exit)",            cmd_logout },
    { "fetch",  "[-o FILE] URL  get a web page (also: curl, wget)", 0 },
    { "ping",   "HOST; also host NAME, ifconfig, netstat, nc, traceroute, firewall, vpn: the network", 0 },
    { "PROGRAM","[ARGS] [&]  run /bin/PROGRAM (&: do not wait)", 0 },
    { "exit",   "end this session",                         cmd_logout },
    { "poweroff", "turn the machine off (root)",            cmd_power },
    { "reboot", "restart the machine (root)",               cmd_power },
    { "suspend", "[N]  sleep (suspend to RAM) until the power button, the lid, or N s (root)", cmd_power },
};
#define NCMD (sizeof cmds / sizeof cmds[0])

static int cmd_help(int ac, char **av)
{
    (void)ac; (void)av;
    for (size_t i = 0; i < NCMD; i++) printf("  %-8s %s\n", cmds[i].name, cmds[i].help);
    printf("  Anything else runs a program: /bin/NAME, or a path with a '/'.\n");
    return 0;
}

static int batch;                       /* sh -c: no "exit status" message (the caller tells), no jobs */
static void on_int(int sig) { (void)sig; }   /* (what it interrupted returns -EINTR) */

/* Start a program; unless bg, wait for it -> its exit status (bg: its pid).
 * At the prompt, it is a job: a group of its own, the terminal's foreground
 * while it runs. */
static long job(const char *path, const char *args, int bg)
{
    mk_spawn_t o = { .flags = SPAWN_PGROUP };
    long pid = spawn_file(path, args, -1, -1, batch ? 0 : &o);
    if (pid < 0 || bg) return pid;
    int st = 0;
    if (!batch) con_fg((int)pid);
    while (sys_wait((int)pid, &st, 0) == -EINTR) ;
    if (!batch) con_fg(me.pid);
    return st;
}

/* A command that is not there: an add-on package's (/etc/pkg.cmds) says which. */
static void not_found(const char *name, int bare)
{
    char *t = bare ? file_get("/etc/pkg.cmds", 0) : 0, *p = t;
    size_t n = strlen(name);
    while (p && *p && !(!memcmp(p, name, n) && p[n] == ' ')) p = strchr(p, '\n') ? strchr(p, '\n') + 1 : p + strlen(p);
    if (p && *p) {
        char *e = strchr(p + n + 1, '\n');
        if (e) *e = 0;
        printf("%s: not installed: it comes with the add-on package %s (pkg install %s)\n", name, p + n + 1, p + n + 1);
    } else printf("%s: unknown command (try 'help')\n", name);
    free(t);
}

/* A program from the disk; it gets "name args" as its argument string.
 * -> its exit status (127: not found, 126: could not start). */
static int program(int ac, char **av)
{
    int bg = ac > 1 && !strcmp(av[ac - 1], "&");
    if (bg) av[--ac] = 0;
    char path[FS_PATH], args[256];
    size_t n = 0;
    const char *base = av[0] + strlen(av[0]);
    while (base > av[0] && base[-1] != '/') base--;
    if (base != av[0]) strlcpy(path, av[0], sizeof path);
    else { strlcpy(path, "/bin/", sizeof path); strlcpy(path + 5, av[0], sizeof path - 5); }
    for (int i = 0; i < ac && n < sizeof args - 1; i++) {
        if (i) args[n++] = ' ';
        for (const char *w = i ? av[i] : base; *w && n < sizeof args - 1; w++) args[n++] = *w == ' ' ? '\003' : *w;   /* (__start puts the space back) */
    }
    if (n >= sizeof args) n = sizeof args - 1;
    args[n] = 0;
    long r = job(path, args, bg);                    /* "cmd &": do not wait for it */
    if (bg && r > 0) { printf("[%ld]\n", r); return 0; }
    int sig = EXIT_SIGNO(r);
    if (r == -ENOENT) { not_found(av[0], base == av[0]); return 127; }
    if (sig) { if (sig != SIGINT) printf("%s: %s\n", av[0], sigwhy(sig)); return 128 + sig; }   /* (Ctrl-C: "^C" shown) */
    if (r < 0) { printf("%s: %s\n", av[0], errstr(r)); return 126; }
    else if (r && !batch) printf("%s: exit status %ld\n", av[0], r);
    return (int)r;
}

/* One line: split into words ("..." keeps spaces, a word that starts
 * with '#' starts a comment), then a built-in command or a program -> its status. */
static int line_run(char *line)
{
    char *v[32];
    int c = 0;
    for (char *p = line, *o; *p && c < 31; ) {
        while (*p == ' ' || *p == '\t' || *p == '\n') p++;
        if (!*p || *p == '#') break;
        v[c++] = o = p;
        for (int q = 0; *p && (q || (*p != ' ' && *p != '\t' && *p != '\n')); p++)
            if (*p == '"') q = !q; else *o++ = *p;
        if (*p) p++;
        *o = 0;
    }
    v[c] = 0;
    if (!c) return 0;
    size_t i = 0;
    while (i < NCMD && strcmp(cmds[i].name, v[0])) i++;
    if (i < NCMD && cmds[i].run) return cmds[i].run(c, v);
    return program(c, v);
}

/* Programs started with '&' that have ended since the last prompt. */
static void reap(void)
{
    int st;
    long pid;
    while ((pid = sys_wait(-1, &st, WAIT_NOHANG)) > 0)
        if (EXIT_SIGNO(st)) printf("[%ld] %s\n", pid, sigwhy(EXIT_SIGNO(st)));
        else printf("[%ld] done, status %d\n", pid, st);
}

int main(int ac, char **av)
{
    char line[512], host[32] = "sieos";
    long n;
    sys_ident(0, &me);
    if (acct_user(0, me.uid, &user)) { strlcpy(user.name, me.uid ? "?" : "root", sizeof user.name); strlcpy(user.home, "/", 2); }
    char *hn = file_get("/etc/hostname", 0);
    if (hn) { strlcpy(host, hn, sizeof host); char *e = strchr(host, '\n'); if (e) *e = 0; free(hn); }
    if (ac > 2 && !strcmp(av[1], "-c")) {          /* sh -c LINE: its words as one line again */
        size_t n = 0;
        for (int i = 2; i < ac && n < sizeof line - 1; i++) {
            if (i > 2) line[n++] = ' ';
            n += strlcpy(line + n, av[i], sizeof line - n);
        }
        line[n < sizeof line ? n : sizeof line - 1] = 0;
        batch = 1;
        return line_run(line);
    }
    signal(SIGINT, on_int);                        /* Ctrl-C while no job runs: for us */
    con_fg(me.pid);
    if (ac > 1 && !strcmp(av[1], "-l")) {          /* a login shell: start at home, say welcome */
        long h = fs_open("/etc/motd", FS_RDONLY, 0);
        printf("\n");
        if (h >= 0) { if ((n = fs_read(h, 0, io, sizeof io)) > 0) con_write(io, n); fs_close(h); }
        if (fs_chdir(user.home)) fs_chdir("/");
    }
    for (;;) {
        reap();
        printf("%s@%s:%s%s ", user.name, host, fs_getcwd(), me.uid ? "$" : "#");
        n = con_read(line, sizeof line - 1);
        if (n == -EIO) return 0;                      /* our terminal is gone (a closed window) */
        if (n <= 0) { if (n == 0) printf("\n"); continue; }
        line[n] = 0;
        line_run(line);
    }
}
