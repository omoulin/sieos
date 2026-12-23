/*
 * settings.c - The Settings window (docs/desktop.md): a window of the
 * desktop, like the editor, on every machine:
 *
 *   Screen     its size, where the screen can take any (QEMU's VGA and
 *              ramfb, the Pi 4's firmware, the Intel display and its panel's
 *              own size); a firmware's fixed screen says its size. A new
 *              size shows at once and goes back by itself after 15 s unless
 *              kept (a monitor that cannot show it is never a dead end); the
 *              panel's brightness (the Intel display). Kept in /etc/display.conf.
 *   Power      (laptops: the ACPI server) the battery; the lid closed: the
 *              screen off, or sleep. Kept in /etc/display.conf (lid=).
 *   Look       the size of everything, 50% to 400% (draw.c's zoom); the
 *              palette: day, night, or auto by the clock (night from 19:00
 *              to 7:00): the user's own (~/.look), applied at login.
 *   Mouse      the pointer's speed, left- or right-handed buttons, the
 *              wheel's direction: the user's own (~/.mouse), applied at login.
 *   Sound      the volume, or mute (the audio server's, docs/audio.md).
 *   Bluetooth  on or off, a scan, the devices found and bonded; Pair shows
 *              the 6 digits to compare (Yes / No) or to type on a keyboard;
 *              Forget (docs/bluetooth.md). Root's password unless root.
 *   Keyboard   its light, when it has one the USB server drives (the
 *              Legion's): off, low, high, and a colour; kept by the server.
 *   Firewall   on or off, pings answered or not, the rules in order (Remove),
 *              a new one (allow or block, in or out, TCP/UDP/any, a port or
 *              a range, an address or a network), what it blocked last; the
 *              network server keeps them (docs/net.md). Root's password unless root.
 *   VPN        the tunnel's state, the connections kept in /etc/vpn: Connect,
 *              Disconnect, Remove; a WireGuard or OpenVPN file added; /bin/vpn
 *              does the work (docs/vpn.md). Root's password unless root.
 *   Assistant  sia's model: the local one, or an online one with an
 *              OpenAI-compatible API (server URL, model name, API key). A
 *              system setting: root's password is asked unless root is
 *              logged in. Kept in /etc/sia.conf, the key in /etc/sia.key
 *              (root only); a running sia restarts with them.
 *
 * Part of SIEOS. (c) Olivier Moulin. SPDX-License-Identifier: GPL-3.0-only
 */
#include "atlas.h"
#include "mk/crypto.h"                   /* wipe */

#define TOP 48                           /* the window's title strip */
#define ROW 54                           /* a row of buttons or a field */
enum { S_BODY, S_SIZE = 10, S_SPEED = 30, S_HAND = 40, S_WHEEL = 50, S_SIA = 60, S_FIELD = 70,
       S_APPLY = 80, S_KEEP = 90, S_BACK, S_LOOK = 100, S_ZOOM = 110, S_NIGHT = 120, S_BRIGHT = 130, S_OUT = 140, S_KBL = 150, S_KBLC = 160, S_LID = 170,
       S_PAGE = 180, S_WSCAN = 200, S_WNET = 210, S_WJOIN = 250, S_WFORGET,
       S_BPOW = 260, S_BSCAN = 262, S_BPAIR, S_BFORGET, S_BYES, S_BNO, S_BCONN, S_BDEV = 270, S_VOL = 300,
       S_FWON = 330, S_FWPING = 332, S_FWACT = 334, S_FWDIR = 336, S_FWPROTO = 338, S_FWADD = 341, S_FWDEL, S_FWRULE = 350,
       S_VUP = 390, S_VDOWN, S_VDEL, S_VADD, S_VSEL = 400 };
enum { F_URL, F_MODEL, F_KEY, F_ROOTPW, F_WPASS, F_FWPORT, F_FWADDR, F_VFILE, F_VUSER, F_VPASS, NF };   /* (S_FIELD + NF: S_APPLY at most) */

static const int sizes[][2] = { { 1280, 720 }, { 1366, 768 }, { 1600, 900 }, { 1920, 1080 }, { 2560, 1440 } };
#define NSIZE (int)(sizeof sizes / sizeof sizes[0])
static int nat[2];                       /* the screen's own size, if it has one (screen_native) */
static const int brights[] = { 10, 25, 50, 75, 100 };
static const int zooms[] = { 50, 75, 100, 125, 150, 200, 300, 400 };
#define NZOOM 8
static const int speeds[] = { 50, 100, 150, 200 };
static const char *speed_names[] = { "Slow", "Normal", "Fast", "Faster" };

static long port;
static int scroll, field = -1, remote, key_set;
static char fields[NF][200], msg[100];
static int msg_err, vol = -1;           /* vol: AUDIO_VOL's answer; -1: not asked yet, -2: no sound card */
static int nouts, osel;                  /* the sound outputs (AUDIO_OUT), the one playing */
static char onames[96];
static const char *outs[5];
static int kbl = -1, kbl_rgb;           /* the keyboard light's level (-1: none), its colour */
static const struct { const char *name; int rgb; } kcol[KBL_NCOL] = KBL_COLOURS;
static struct { int on, w, h; } back;    /* a new size not kept yet: the old one */
static volatile unsigned gen;            /* (which countdown is the current one) */

/* The Network section's own state: the chip's status, the last scan. */
static int wifi_have, wifi_sel = -1, wifi_n;
static wifi_status_t wstat;
static wifi_net_t wnets[WIFI_MAXNET];

/* The Bluetooth section's: the server's status, its devices, the one picked. */
static int bt_have, bt_sel = -1, bt_n, bt_wait;       /* bt_wait: half seconds to follow a connection */
static volatile int bt_busy, bt_ticking;
static bt_status_t bst;
static bt_dev_t bdev[BT_MAXDEV];

/* The Firewall section's: the network server's rules, the one picked, the new one's choices. */
static net_fw_t fwst;
static int fw_have, fw_sel = -1, fw_allow = 1, fw_out, fw_proto;   /* fw_proto: 0 TCP, 1 UDP, 2 any */
static char frule[NET_FW_MAX][64];

/* The VPN section's: the tunnel (NET_TUN), the connections in /etc/vpn, the one picked. */
#define NVPN 12
static net_tun_t vst;
static char vname[NVPN][32];
static int vkind[NVPN], vn, vsel = -1, vwait;         /* vwait: half seconds to follow a connection */

void settings_init(long atlas_port) { port = atlas_port; }

/* The Bluetooth server, only if it runs (none: no adapter). */
static long bt_call(msg_t *m)
{
    long p = port_find("bt");
    if (p <= 0) return -ENOENT;
    long e = ipc_call(p, m);
    return e < 0 ? e : (long)m->w[0];
}
static void bt_refresh(void)
{
    msg_t m = { .w = { BT_STATUS }, .rbuf = &bst, .rlen = sizeof bst };
    bt_have = bt_call(&m) == 0 && m.rlen == sizeof bst;
    msg_t l = { .w = { BT_LIST }, .rbuf = bdev, .rlen = sizeof bdev };
    long n = bt_have ? bt_call(&l) : 0;
    bt_n = n > 0 ? (int)n : 0;
    if (bt_sel >= bt_n) bt_sel = -1;
    bt_busy = bt_have && (bst.scanning || bst.pair == BTP_BUSY || bst.pair == BTP_CONFIRM || bst.pair == BTP_PASSKEY || bt_wait-- > 0);
    bt_busy |= vwait > 0;
}
static void bt_ticker(void *a)                           /* twice a second while something goes on */
{
    (void)a;
    for (int i = 0; i < 300 && (bt_busy || !i); i++) { sys_sleep(500000000); msg_t m = { .w = { ATLAS_BT } }; ipc_call(port, &m); }
    bt_ticking = 0;
}
static void bt_follow(void) { bt_refresh(); if (!bt_ticking) { bt_ticking = 1; thread_start(bt_ticker, 0, 4096); } }
static long audio_call(uint64_t op, uint64_t v);
static void vpn_refresh(void);
int settings_bt_tick(void) { vpn_refresh(); bt_refresh(); if (vol >= 0) audio_call(AUDIO_OUT, AUDIO_ASK); return 1; }   /* (headphones: a new output) */

/* The audio server (it starts when first used): its volume; its outputs
 * (names, one a line). */
static long audio_call(uint64_t op, uint64_t v)
{
    static long ap;
    msg_t m = { .w = { op, v }, .rbuf = onames, .rlen = sizeof onames - 1 };
    long e = call_named(&ap, "audio", &m, 1);
    if (e >= 0 && op == AUDIO_OUT && (long)m.w[0] >= 0) {
        osel = (int)m.w[0]; nouts = 0;
        onames[m.rlen] = 0;
        for (char *p = onames, *n; nouts < 5 && (n = strchr(p, '\n')); p = n + 1) { *n = 0; outs[nouts++] = p; }
    }
    return e < 0 ? -2 : (long)m.w[0];
}
static long audio_vol(uint64_t v) { return audio_call(AUDIO_VOL, v); }

/* The keyboard light (port "kblight", only if there is one). -> the level, or -error. */
static long kbl_call(uint64_t op, int lv, int rgb)
{
    long p = port_find("kblight");
    msg_t m = { .w = { op, (uint64_t)lv, (uint64_t)rgb } };
    long e = p <= 0 ? -ENOENT : ipc_call(p, &m);
    if (e >= 0 && (long)m.w[0] >= 0) kbl_rgb = (int)m.w[1];
    return e < 0 ? e : (long)m.w[0];
}
static void kbl_set(int lv, int rgb)
{
    if (kbl_call(KBL_SET, lv, rgb) >= 0) kbl = lv;
    say("atlas: settings: keyboard light %d %06x\n", lv, rgb);
}

/* Ask the Wi-Fi server for its status (if one is running). */
static void wifi_refresh(void)
{
    msg_t m = { .w = { WIFI_STATUS }, .rbuf = &wstat, .rlen = sizeof wstat };
    wifi_have = atlas_wifi(&m) == 0 && m.rlen == sizeof wstat;
}

/* The firewall's state from the network server (NET_FIREWALL; a look, not a use). */
static long fw_call(int set)
{
    static long np;
    msg_t m = { .w = { NET_FIREWALL, (uint64_t)set }, .rbuf = set ? 0 : &fwst, .rlen = set ? 0 : sizeof fwst,
                .sbuf = set ? &fwst : 0, .slen = set ? sizeof fwst : 0 };
    long e = call_named(&np, "net", &m, 1);
    if (!set) fw_have = e >= 0 && (long)m.w[0] == 0 && m.rlen == sizeof fwst;
    if (!set && !fw_have) fwst.nrules = 0;
    for (int i = 0; i < fwst.nrules; i++) fw_rule_str(&fwst.rule[i], frule[i]);
    if (fw_sel >= fwst.nrules) fw_sel = -1;
    return e < 0 ? e : (long)m.w[0];
}

/* The tunnel's state, and the connections kept (NAME.conf: WireGuard, NAME.ovpn). */
static void vpn_refresh(void)
{
    static long np;
    char was[32];
    strlcpy(was, vsel >= 0 ? vname[vsel] : "", sizeof was);
    msg_t m = { .w = { NET_TUN, NET_TUN_INFO }, .rbuf = &vst, .rlen = sizeof vst };
    long e = call_named(&np, "net", &m, 1);
    if (e < 0 || (long)m.w[0] < 0 || m.rlen != sizeof vst) memset(&vst, 0, sizeof vst);
    if (vwait > 0) {                                     /* (until it is up, or failed) */
        vwait--;
        if (vst.pid && (!strcmp(vst.state, "connected") || !memcmp(vst.state, "error", 5))) vwait = 0;
        if (!vwait) say("atlas: settings: vpn %s: %s\n", vst.name, vst.state);
    }
    vn = 0; vsel = -1;
    long h = fs_open("/etc/vpn", FS_RDONLY | FS_DIRECTORY, 0), n;
    if (h < 0) return;
    static char buf[2048];
    char name[256];
    uint64_t cs = 0, ino;
    int type;
    while ((n = fs_readdir(h, &cs, buf, sizeof buf)) > 0)
        for (const char *p = buf; fs_dirent(&p, buf + n, &ino, &type, name); ) {
            size_t l = strlen(name);
            int wg = l > 5 && !strcmp(name + l - 5, ".conf");
            if (vn == NVPN || l < 6 || l > 36 || (!wg && strcmp(name + l - 5, ".ovpn"))) continue;
            name[l - 5] = 0;
            strlcpy(vname[vn], name, sizeof vname[0]);
            vkind[vn] = wg ? NET_TUN_WG : NET_TUN_OVPN;
            if (!strcmp(name, was)) vsel = vn;
            vn++;
        }
    fs_close(h);
    if (vsel < 0 && vn == 1) vsel = 0;
}

static int starts(const char *s, const char *with) { while (*with) if (*s++ != *with++) return 0; return 1; }

/* A "key=value" line of a small settings file -> val (empty if none). */
static void conf_val(const char *text, const char *key, char *val, size_t cap)
{
    size_t kl = strlen(key);
    val[0] = 0;
    for (const char *p = text; p && *p; ) {
        if (starts(p, key) && p[kl] == '=') {
            size_t i = 0;
            for (p += kl + 1; *p && *p != '\n' && i + 1 < cap; ) val[i++] = *p++;
            val[i] = 0;
            return;
        }
        p = strchr(p, '\n');
        if (p) p++;
    }
}

/* Opened: what sia uses now. */
void settings_open(void)
{
    size_t n = 0;
    char *c = file_get("/etc/sia.conf", &n), v[16];
    conf_val(c, "backend", v, sizeof v);
    remote = !strcmp(v, "remote");
    conf_val(c, "url", fields[F_URL], sizeof fields[0]);
    conf_val(c, "api_model", fields[F_MODEL], sizeof fields[0]);
    free(c);
    siefs_stat_t st;
    key_set = !fs_stat("/etc/sia.key", &st, 1) && st.size > 0;
    wipe(fields[F_KEY], sizeof fields[0]);
    wipe(fields[F_WPASS], sizeof fields[0]);
    wipe(fields[F_ROOTPW], sizeof fields[0]);
    wifi_sel = -1; wifi_n = 0;
    wifi_refresh();
    bt_sel = -1;
    bt_refresh();
    fw_sel = -1;
    fw_call(0);
    vsel = -1; vwait = 0;
    vpn_refresh();
    wipe(fields[F_VPASS], sizeof fields[0]);
    if (vol != -2) vol = port_find("audio") > 0 ? audio_vol(AUDIO_ASK) : -1;   /* (not started just for this) */
    if (vol >= 0) audio_call(AUDIO_OUT, AUDIO_ASK);
    kbl = (int)kbl_call(KBL_GET, 0, 0);
    field = -1; scroll = 0; msg[0] = 0;
    say("atlas: settings open (wifi %s)\n", wifi_have ? "present" : "none");
}
void settings_close(void)
{
    wipe(fields[F_KEY], sizeof fields[0]);
    wipe(fields[F_ROOTPW], sizeof fields[0]);
    wipe(fields[F_VPASS], sizeof fields[0]);
    field = -1;
}

/* ---- The screen's size: a new one, then 15 s to keep it. */
static void countdown(void *arg)
{
    unsigned g = (unsigned)(uintptr_t)arg;
    sys_sleep(15000000000ULL);
    if (g != gen) return;
    msg_t m = { .w = { ATLAS_REVERT } };
    ipc_call(port, &m);
}
static void set_size(int w, int h)
{
    int ow, oh;
    atlas_screen(&ow, &oh);
    if (w == ow && h == oh) return;
    int was = back.on;
    if (!back.on) { back.w = ow; back.h = oh; }
    back.on = 1;                                         /* (before the new picture: it shows Keep) */
    if (atlas_set_size(w, h)) { back.on = was; strlcpy(msg, "This screen cannot take that size.", sizeof msg); msg_err = 1; return; }
    gen++;
    thread_start(countdown, (void *)(uintptr_t)gen, 4096);
    say("atlas: screen size %d x %d (back to %d x %d in 15 s unless kept)\n", w, h, back.w, back.h);
}
void settings_revert(void)                /* ATLAS_REVERT: the countdown ended */
{
    if (!back.on) return;
    back.on = 0;
    atlas_set_size(back.w, back.h);
    say("atlas: screen size back to %d x %d\n", back.w, back.h);
    redraw();
}
/* A configuration file with these "key=value" lines replaced (/etc/display.conf, /etc/sia.conf). */
static long conf_set(const char *path, const char *const *kv, int n)
{
    static char out[2048];
    char tmp[64];
    size_t len = 0, fl = 0;
    char *f = file_get(path, &fl), *p = f;
    while (p && *p) {                                    /* the other lines, as they were */
        char *e = strchr(p, '\n');
        size_t l = e ? (size_t)(e - p) : strlen(p);
        int mine = 0;
        for (int i = 0; i < n; i++) { size_t kl = strchr(kv[i], '=') - kv[i] + 1; if (l >= kl && !memcmp(p, kv[i], kl)) mine = 1; }
        if (!mine && l && len + l + 2 < sizeof out) { memcpy(out + len, p, l); len += l; out[len++] = '\n'; }
        p = e ? e + 1 : p + l;
    }
    free(f);
    for (int i = 0; i < n; i++) {
        size_t l = strlen(kv[i]);
        if (len + l + 2 >= sizeof out) return -ENOSPC;
        memcpy(out + len, kv[i], l); len += l; out[len++] = '\n';
    }
    strlcpy(tmp + strlcpy(tmp, path, sizeof tmp - 4), ".new", 5);
    long h = fs_open(tmp, FS_WRONLY | FS_CREAT | FS_TRUNC, 0644);
    if (h < 0) return h;
    long r = fs_write(h, 0, out, len);
    fs_close(h);
    return r < 0 ? r : fs_rename(tmp, path);
}
static void keep(void)
{
    int w, h;
    atlas_screen(&w, &h);
    back.on = 0; gen++;
    char line[32], *p = line + strlcpy(line, "size=", sizeof line);
    p += num(p, w); *p++ = 'x'; p[num(p, h)] = 0;
    const char *kv[1] = { line };
    conf_set("/etc/display.conf", kv, 1);
    say("atlas: screen size %d x %d kept\n", w, h);
}
static void set_bright(int pct)                          /* the panel's backlight (the Intel display) */
{
    char line[24];
    strlcpy(line, "brightness=", sizeof line);
    line[11 + num(line + 11, screen_backlight(pct))] = 0;
    const char *kv[1] = { line };
    conf_set("/etc/display.conf", kv, 1);
}

/* ---- The assistant's model: /etc/sia.conf (these keys replaced), /etc/sia.key. */

static void apply_sia(void)
{
    msg_err = 1;
    const char *u = fields[F_URL];
    if (remote && !starts(u, "http://") && !starts(u, "https://")) { strlcpy(msg, "The server URL starts with http:// or https://", sizeof msg); return; }
    if (remote && !fields[F_MODEL][0]) { strlcpy(msg, "Give the model's name at that service.", sizeof msg); return; }
    if (atlas_uid() != 0) {                              /* a system setting: root says yes */
        if (!fields[F_ROOTPW][0]) { strlcpy(msg, "Root's password is needed to change this.", sizeof msg); field = F_ROOTPW; return; }
        char req[160], *p = req;
        p += strlcpy(p, "root", 8) + 1;
        p += strlcpy(p, fields[F_ROOTPW], 128) + 1;
        msg_t m = { .w = { AUTH_CHECK }, .sbuf = req, .slen = p - req };
        strlcpy(msg, "checking...", sizeof msg);
        redraw();
        long r = atlas_auth(&m);
        wipe(req, sizeof req);
        wipe(fields[F_ROOTPW], sizeof fields[0]);
        if (r < 0) { strlcpy(msg, "Wrong password for root.", sizeof msg); say("atlas: settings: root's password refused\n"); return; }
    }
    char b[24], url[220], model[80];
    strlcpy(b, remote ? "backend=remote" : "backend=local", sizeof b);
    strlcpy(url + strlcpy(url, "url=", sizeof url), u, sizeof url - 4);
    strlcpy(model + strlcpy(model, "api_model=", sizeof model), fields[F_MODEL], sizeof model - 10);
    const char *kv[3] = { b, url, model };
    long r = conf_set("/etc/sia.conf", kv, remote ? 3 : 1);
    if (!r && remote && fields[F_KEY][0]) {              /* a new key (empty: the old one stays) */
        long h = fs_open("/etc/sia.key", FS_WRONLY | FS_CREAT | FS_TRUNC, 0600);
        if (h < 0) r = h;
        else { fs_chmod("/etc/sia.key", 0600); r = fs_write(h, 0, fields[F_KEY], strlen(fields[F_KEY])); fs_close(h); if (r > 0) r = 0; key_set = 1; }
    }
    wipe(fields[F_KEY], sizeof fields[0]);
    if (r) { strlcpy(msg, "Could not save the settings.", sizeof msg); return; }
    if (port_find("sia") > 0) {                          /* a running sia: restart it with them */
        long sia = 0;
        msg_t m = { .w = { SIA_CONFIG }, .sbuf = b, .slen = strlen(b) + 1 };
        call_named(&sia, "sia", &m, 0);
    }
    msg_err = 0;
    strlcpy(msg, remote ? "Saved: sia uses the online model." : "Saved: sia uses the model on this computer.", sizeof msg);
    say("atlas: settings: sia %s\n", remote ? "online" : "local");
    field = -1;
}

/* Root's password, for a system setting (Join/Forget), the way apply_sia
 * does: logged in as root, or the password in F_ROOTPW checks out. */
static int check_root(void)
{
    if (atlas_uid() == 0) return 1;
    if (!fields[F_ROOTPW][0]) { strlcpy(msg, "Root's password is needed to change this.", sizeof msg); msg_err = 1; field = F_ROOTPW; return 0; }
    char req[160], *p = req;
    p += strlcpy(p, "root", 8) + 1;
    p += strlcpy(p, fields[F_ROOTPW], 128) + 1;
    msg_t m = { .w = { AUTH_CHECK }, .sbuf = req, .slen = p - req };
    long r = atlas_auth(&m);
    wipe(req, sizeof req);
    wipe(fields[F_ROOTPW], sizeof fields[0]);
    if (r < 0) { strlcpy(msg, "Wrong password for root.", sizeof msg); msg_err = 1; return 0; }
    return 1;
}

/* ---- The Network section's actions. */
static void wifi_scan(void)
{
    msg_t m = { .w = { WIFI_SCAN }, .rbuf = wnets, .rlen = sizeof wnets };
    long r = atlas_wifi(&m);                              /* (blocks a few seconds: the chip scans) */
    wifi_n = r > 0 ? (int)r : 0; wifi_sel = -1;
    wifi_refresh();
    msg_err = r < 0;
    strlcpy(msg, r < 0 ? "No Wi-Fi on this machine." : "Scan done.", sizeof msg);
    say("atlas: settings: wifi scan, %d networks\n", wifi_n);
}
static void wifi_join(void)
{
    if (wifi_sel < 0 || wifi_sel >= wifi_n) { strlcpy(msg, "Pick a network first.", sizeof msg); msg_err = 1; return; }
    if (!check_root()) return;
    char req[128];
    size_t a = strlcpy(req, wnets[wifi_sel].ssid, sizeof req) + 1;
    if (wnets[wifi_sel].security == WIFI_WPA2) a += strlcpy(req + a, fields[F_WPASS], sizeof req - a) + 1;
    else req[a++] = 0;
    msg_t m = { .w = { WIFI_JOIN }, .sbuf = req, .slen = a };
    long r = atlas_wifi(&m);
    wipe(req, sizeof req); wipe(fields[F_WPASS], sizeof fields[0]);
    msg_err = r < 0;
    strlcpy(msg, r < 0 ? "Could not join that network." : "Joining...", sizeof msg);
    wifi_refresh();
    say("atlas: settings: wifi join %s -> %ld\n", wnets[wifi_sel].ssid, r);
}
static void wifi_forget(void)
{
    if (!check_root()) return;
    msg_t m = { .w = { WIFI_FORGET } };
    long r = atlas_wifi(&m);
    msg_err = r < 0;
    strlcpy(msg, r < 0 ? "Could not do that." : "Forgotten.", sizeof msg);
    wifi_refresh();
    say("atlas: settings: wifi forget -> %ld\n", r);
}

/* ---- The Firewall section's actions: the whole set sent back, changed. */
static void fw_apply(const char *done)
{
    long r = fw_call(1);
    msg_err = r < 0;
    strlcpy(msg, r == -EPERM ? "Root's password is needed to change this." : r < 0 ? "Could not change the firewall." : done, sizeof msg);
    say("atlas: settings: firewall %s, ping %s, %d rules -> %ld\n", fwst.on ? "on" : "off", fwst.ping ? "on" : "off", fwst.nrules, r);
    fw_call(0);
}
static void fw_add(void)
{
    char t[160], *p = t;
    net_fwrule_t r;
    p += strlcpy(p, fw_allow ? "allow " : "block ", 8);
    p += strlcpy(p, fw_out ? "out " : "in ", 8);
    p += strlcpy(p, fw_proto == 0 ? "tcp " : fw_proto == 1 ? "udp " : "any ", 8);
    p += strlcpy(p, fields[F_FWPORT], 40);
    if (fields[F_FWADDR][0]) { p += strlcpy(p, " to ", 8); strlcpy(p, fields[F_FWADDR], 40); }
    msg_err = 1;
    if (fw_rule_parse(t, &r)) { strlcpy(msg, "The port is a number or a range (6000-6010), the address a.b.c.d or a.b.c.d/24.", sizeof msg); return; }
    if (fwst.nrules >= NET_FW_MAX) { strlcpy(msg, "No room for more rules.", sizeof msg); return; }
    if (!check_root()) return;
    fwst.rule[fwst.nrules++] = r;
    fw_apply("Rule added.");
    if (!msg_err) { fields[F_FWPORT][0] = fields[F_FWADDR][0] = 0; field = -1; }
}
static void fw_toggle(int *what, int v, const char *done)
{
    if (*what == v || !check_root()) return;
    *what = v;
    fw_apply(done);
}
static void fw_remove(void)
{
    if (fw_sel < 0 || fw_sel >= fwst.nrules || !check_root()) return;
    memmove(fwst.rule + fw_sel, fwst.rule + fw_sel + 1, (size_t)(fwst.nrules - fw_sel - 1) * sizeof fwst.rule[0]);
    fwst.nrules--; fw_sel = -1;
    fw_apply("Rule removed.");
}

/* ---- The VPN section's actions. /bin/vpn runs as root: in the background
 * for a connection (its state is netd's to tell), on our console channel
 * for the rest (what it says is shown). */
static int has(const char *s, const char *w) { for (; *s; s++) if (starts(s, w)) return 1; return 0; }
static void vpn_say(const char *s, int bad) { strlcpy(msg, s, sizeof msg); msg_err = bad; }
static long vpn_run(const char *cmd, const char *arg, int con)
{
    char a[256], *p = a + strlcpy(a, "vpn ", 5);
    p += strlcpy(p, cmd, 16);
    for (; *arg && p < a + sizeof a - 1; arg++) *p++ = *arg == ' ' ? '\003' : *arg;    /* (a space in a word) */
    *p = 0;
    mk_spawn_t o = { .flags = con ? SPAWN_CONSOLE : SPAWN_PGROUP };
    if (con) { strlcpy(o.console, "atlas#", sizeof o.console); num(o.console + 6, VPN_CHAN); }
    long r = spawn_file("/bin/vpn", a, 0, 0, &o);
    if (r < 0) vpn_say("Cannot start /bin/vpn.", 1);
    return r;
}
static void vpn_down(void)
{
    static long np;
    msg_t m = { .w = { NET_TUN, NET_TUN_DOWN } };
    call_named(&np, "net", &m, 1);
}
static void vpn_connect(void)
{
    if (vsel < 0 || !check_root()) return;
    if (vkind[vsel] == NET_TUN_OVPN && fields[F_VUSER][0]) {      /* NAME.auth: the user, the password */
        char p[64], t[404];
        size_t n = strlcpy(t, fields[F_VUSER], 200);
        t[n++] = '\n'; n += strlcpy(t + n, fields[F_VPASS], 200); t[n++] = '\n';
        strlcpy(p, "/etc/vpn/", sizeof p); strlcpy(p + 9, vname[vsel], 33); strlcpy(p + strlen(p), ".auth", 6);
        long h = fs_open(p, FS_WRONLY | FS_CREAT | FS_TRUNC, 0600), r = h < 0 ? h : fs_write(h, 0, t, n);
        if (h >= 0) fs_close(h);
        wipe(t, sizeof t); wipe(fields[F_VPASS], sizeof fields[0]);
        if (r < 0) { vpn_say("Could not keep the password.", 1); return; }
        fields[F_VUSER][0] = 0;
    }
    if (vst.pid) vpn_down();
    if (vpn_run("run -b ", vname[vsel], 0) < 0) return;
    vpn_say("", 0);
    say("atlas: settings: vpn connect %s\n", vname[vsel]);
    vwait = 80; field = -1;
    bt_follow();
}
static void vpn_disconnect(void)
{
    if (!check_root()) return;
    vpn_down();
    vwait = 0;
    vpn_refresh();
    vpn_say("Disconnected.", 0);
    say("atlas: settings: vpn disconnected\n");
}
static void vpn_remove(void)
{
    if (vsel < 0 || !check_root()) return;
    if (vst.pid && !strcmp(vst.name, vname[vsel])) vpn_down();
    vpn_run("remove ", vname[vsel], 1);
}
static void vpn_add(void)
{
    const char *f = fields[F_VFILE];
    char p[232];
    if (!f[0]) { vpn_say("Which file? A WireGuard .conf or an OpenVPN .ovpn.", 1); field = F_VFILE; return; }
    size_t n = f[0] == '~' ? strlcpy(p, atlas_home(), sizeof p) : f[0] == '/' ? 0 : strlcpy(p, atlas_home(), sizeof p - 1);
    if (f[0] != '~' && f[0] != '/') p[n++] = '/';
    if (n + strlen(f) >= sizeof p) { vpn_say("Too long a path.", 1); return; }
    strlcpy(p + n, f + (f[0] == '~'), sizeof p - n);
    if (check_root()) vpn_run("import ", p, 1);
}
int settings_vpn_con(long from, msg_t *m, const char *data)
{
    if ((int)m->w[3] != VPN_CHAN) return 0;
    if (m->w[0] == CON_WRITE && m->uid == 0) {
        static char line[100];
        static size_t n;
        for (uint64_t i = 0; i < m->rlen; i++) {
            if (data[i] != '\n') { if (n < sizeof line - 1) line[n++] = data[i]; continue; }
            line[n] = 0; n = 0;
            vpn_refresh();
            const char *t = line + (starts(line, "vpn: ") ? 5 : 0);
            size_t l = strlen(t);
            int ok = has(t, " kept (") || (l > 8 && !strcmp(t + l - 8, " removed"));
            vpn_say(t, !ok);
            if (ok) { fields[F_VFILE][0] = 0; field = -1; }
            say("atlas: settings: vpn: %s\n", t);
        }
        reply_val(from, m->rlen);
    } else reply_val(from, m->w[0] == CON_READ ? -EIO : 0);
    return 1;
}

/* ---- The Bluetooth section's actions. */
static void bt_do(int req, uint64_t arg, int sel, const char *done)
{
    if (req != BT_SCAN && req != BT_CONFIRM && req != BT_CONNECT && !check_root()) return;
    if (req == BT_CONNECT) bt_wait = 20;
    bt_dev_t d = sel >= 0 ? bdev[sel] : (bt_dev_t){ 0 };
    msg_t m = { .w = { (uint64_t)req, arg }, .sbuf = &d, .slen = sel >= 0 ? sizeof d : 0 };
    long r = bt_call(&m);
    msg_err = r < 0;
    strlcpy(msg, r == -EAGAIN ? "Bluetooth is off or not ready." : r < 0 ? "Could not do that." : done, sizeof msg);
    say("atlas: settings: bluetooth request %d -> %ld\n", req, r);
    bt_follow();
}

/* ---- Drawing. Wide enough: the sections in a sidebar, the chosen one's
 * rows on a card beside it; narrow: every section, one after the other.
 * Rows go from the top (scrolled), only those wholly in view are drawn; a
 * dry pass (nothing drawn: fits() says no) measures the card first. */
#define SBW 200                          /* the sidebar */
static int X0, Y0, X1, Y1, cy, lx, cx, dry, paged, page;
static int fits(int h) { return !dry && cy >= Y0 + TOP + 6 && cy + h <= Y1 - 6; }
static void title(int x, const char *s)  /* (bigger, bold) */
{
    dl_text(x, cy, s, strlen(s), STS, C_TXT, 0, 0, SW, SH);
    dl_text(x + 1, cy, s, strlen(s), STS, C_TXT, 0, 0, SW, SH);
}
static void heading(const char *s)       /* a section's title (in the sidebar instead, when there is one) */
{
    if (paged) return;
    cy += 14;
    if (fits(34)) title(lx, s);
    cy += 44;
}
static void row_label(const char *s)
{
    if (cx == lx) { if (fits(30)) label(lx, cy, s, 2, C_DIM); cy += 34; }
    else if (fits(42)) label(lx, cy + 10, s, 2, C_DIM);
}
/* One choice: its options joined in a segmented control (round at its
 * two ends, a line between options), wrapped onto more rows if narrow. */
#define MAXCH 12
static void segment(const char *const *s, int a, int b, int on, int base, const int *xs, const int *ws)
{
    int x0 = xs[a], x1 = xs[b] + ws[b], y = cy;
    dl_rect(x0, y, x1, y + 42, 21, C_FIELD);
    for (int i = a; i <= b; i++) {
        int x = xs[i], w = ws[i];
        if (i == on) {                                   /* the chosen one: filled, round where the control is */
            if (a == b) dl_rect(x, y, x + w, y + 42, 21, C_ACC);
            else if (i == a) { dl_rect(x, y, x + w, y + 42, 21, C_ACC); dl_rect(x + 21, y, x + w, y + 42, 0, C_ACC); }
            else if (i == b) { dl_rect(x, y, x + w, y + 42, 21, C_ACC); dl_rect(x, y, x + w - 21, y + 42, 0, C_ACC); }
            else dl_rect(x, y, x + w, y + 42, 0, C_ACC);
        } else if (i > a && i - 1 != on) dl_rect(x, y + 9, x + 1, y + 33, 0, C_LINE);   /* (between two options) */
        dl_text(x + 14, y + 10, s[i], strlen(s[i]), SF(2), i == on ? C_INK : C_TXT, 0, 0, SW, SH);
        hitbox(x, y, x + w, y + 42, H_SET, base + i);
        if (atlas_debug) say("atlas: dbg set %d at %d %d\n", base + i, x + w / 2, y + 21);
    }
    dl_frame(x0, y, x1, y + 42, 21, 1, C_LINE);
}
static void choices(const char *name, const char *const *s, int n, int on, int base)
{
    row_label(name);
    int xs[MAXCH], ws[MAXCH], rows[MAXCH], x = cx, r = 0;
    if (n > MAXCH) n = MAXCH;
    for (int i = 0; i < n; i++) {                        /* where each option goes */
        ws[i] = tws(s[i], 2) + 28;
        if (x > cx && x + ws[i] > X1 - 24) { x = cx; r++; }
        xs[i] = x; rows[i] = r;
        x += ws[i];
    }
    for (int a = 0, b; a < n; a = b + 1) {               /* each row of them: one control */
        for (b = a; b + 1 < n && rows[b + 1] == rows[a]; b++) ;
        if (fits(42)) segment(s, a, b, on, base, xs, ws);
        if (b + 1 < n) cy += ROW;
    }
    cy += ROW;
}
static void text_field(const char *name, int f, int secret, const char *empty)
{
    row_label(name);
    if (fits(44)) {
        int on = field == f, n = strlen(fields[f]);
        dl_rect(cx, cy, X1 - 24, cy + 44, 10, C_FIELD);
        dl_frame(cx, cy, X1 - 24, cy + 44, 10, on ? 2 : 1, on ? C_ACC : C_LINE);
        char st[64];
        int k = n < (int)sizeof st - 1 ? n : (int)sizeof st - 1, room = X1 - 24 - cx - 32;
        memset(st, '*', k);
        const char *t = secret ? st : fields[f];
        int len = secret ? k : n, from = 0;
        while (from < len && text_sw(t + from, len - from, SF(2)) > room) from++;   /* (the end, when long) */
        if (len) dl_text(cx + 14, cy + 11, t + from, len - from, SF(2), C_TXT, cx, cy, X1 - 34, cy + 44);
        else if (empty) dl_text(cx + 14, cy + 11, empty, strlen(empty), SF(2), C_DIM, cx, cy, X1 - 34, cy + 44);
        if (on) { int w = text_sw(t + from, len - from, SF(2)); dl_rect(cx + 16 + w, cy + 10, cx + 26 + w, cy + 34, 0, C_ACC); }
        hitbox(cx, cy, X1 - 24, cy + 44, H_SET, S_FIELD + f);
        if (atlas_debug) say("atlas: dbg set %d at %d %d\n", S_FIELD + f, (cx + X1) / 2, cy + 22);
    }
    cy += ROW;
}

/* A slider: n stops, each a click box over its part of the track; the
 * chosen one k (-1: none, no knob); its value v written at the right. */
static void slider(const char *name, int n, int k, int base, const char *v)
{
    row_label(name);
    if (fits(42)) {
        int x0 = cx + 14, x1 = X1 - 60 - tws("Faster", 2), y = cy + 21, half = (x1 - x0) / (2 * (n - 1));
        if (x1 > x0 + 560) x1 = x0 + 560;                /* (not too long) */
        int kx = k < 0 ? x0 : x0 + (x1 - x0) * k / (n - 1);
        dl_rect(x0 - 3, y - 3, x1 + 3, y + 3, 3, C_BAR);
        if (k >= 0) dl_rect(x0 - 3, y - 3, kx + 3, y + 3, 3, C_ACC);
        for (int i = 0; n <= 9 && i < n; i++) {          /* (few stops: each marked under the track) */
            int sx = x0 + (x1 - x0) * i / (n - 1);
            dl_rect(sx - 2, y + 14, sx + 2, y + 18, 2, k >= i ? C_ACC : C_LINE);
        }
        if (k >= 0) { dl_rect(kx - 12, y - 12, kx + 12, y + 12, 12, C_FIELD); dl_frame(kx - 12, y - 12, kx + 12, y + 12, 12, 2, C_ACC); }
        label(x1 + 30, cy + 10, v, 2, C_TXT);
        for (int i = 0; i < n; i++) {
            int sx = x0 + (x1 - x0) * i / (n - 1);
            hitbox(sx - half - (i ? 0 : 16), cy, sx + half + 1 + (i < n - 1 ? 0 : 16), cy + 42, H_SET, base + i);
            if (atlas_debug) say("atlas: dbg set %d at %d %d\n", base + i, sx, cy + 21);
        }
    }
    cy += ROW;
}

static void sec_screen(void)
{
    heading("Screen");
    int w, h, rs = atlas_screen(&w, &h);
    char t[64], *p;
    if (rs) {
        const char *names[NSIZE + 1];
        static char nb[NSIZE + 1][16];
        int on = -1, n = NSIZE + screen_native(&nat[0], &nat[1]);   /* (and the panel's own size) */
        for (int i = 0; i < n; i++) {
            const int *z = i < NSIZE ? sizes[i] : nat;
            p = nb[i]; p += num(p, z[0]); p += strlcpy(p, " x ", 4); p[num(p, z[1])] = 0;
            names[i] = nb[i];
            if (z[0] == w && z[1] == h) on = i;
        }
        choices("Size", names, n, on, S_SIZE);
        if (back.on) {
            p = t + strlcpy(t, "Keep this size? Back to ", sizeof t);
            p += num(p, back.w); p += strlcpy(p, " x ", 4); p += num(p, back.h); strlcpy(p, " in 15 s.", 12);
            if (fits(30)) label(lx, cy, t, 2, C_TXT);
            cy += 38;
            static const char *kb[2] = { "Keep", "Go back" };
            int x = cx;
            for (int i = 0; i < 2; i++) {
                if (fits(42)) x = pill(x, cy, kb[i], i == 0, H_SET, S_KEEP + i) + 10;
                if (fits(42) && atlas_debug) say("atlas: dbg set %d at %d %d\n", S_KEEP + i, x - 60, cy + 21);
            }
            cy += ROW;
        }
    } else {
        row_label("Size");
        p = t; p += num(p, w); p += strlcpy(p, " x ", 4); p += num(p, h); strlcpy(p, ", set by the firmware", 24);
        if (fits(42)) label(cx, cy + 10, t, 2, C_TXT);
        cy += ROW;
    }
    int bl = screen_backlight(-1);
    if (bl >= 0) {
        static const char *bn[5] = { "10%", "25%", "50%", "75%", "100%" };
        int bk = -1;
        for (int i = 0; i < 5; i++) if (brights[i] == bl) bk = i;
        slider("Brightness", 5, bk, S_BRIGHT, bk < 0 ? "" : bn[bk]);
    }
}
static void sec_look(void)
{
    heading("Look");
    static const char *zn[NZOOM] = { "50%", "75%", "100%", "125%", "150%", "200%", "300%", "400%" };
    int zk = -1;
    for (int i = 0; i < NZOOM; i++) if (zooms[i] == atlas_zoom_get()) zk = i;
    slider("Size", NZOOM, zk, S_ZOOM, zk < 0 ? "" : zn[zk]);
    static const char *pn[3] = { "Day", "Night", "Auto" };
    choices("Palette", pn, 3, atlas_look_get(), S_NIGHT);
}
static void sec_mouse(void)
{
    heading("Mouse");
    int sp, sw, rv, k = 1;
    atlas_mouse_get(&sp, &sw, &rv);
    for (int i = 0; i < 4; i++) if (speeds[i] == sp) k = i;
    slider("Pointer speed", 4, k, S_SPEED, speed_names[k]);
    static const char *hands[2] = { "Right-handed", "Left-handed" }, *wheels[2] = { "Normal", "Reversed" };
    choices("Buttons", hands, 2, sw, S_HAND);
    choices("Wheel", wheels, 2, rv, S_WHEEL);
}
static void sec_sound(void)
{
    heading("Sound");
    if (vol == -2) {
        row_label("Volume");
        if (fits(42)) label(cx, cy + 10, "No sound card.", 2, C_TXT);
        cy += ROW;
    } else {
        int vk = vol < 0 ? -1 : vol & AUDIO_MUTE ? 0 : ((vol & 0xFF) + 2) / 5;   /* (stops of 5%; the first: mute) */
        char v[8] = "Mute";
        if (vk > 0) { v[num(v, 5 * vk)] = 0; strlcpy(v + strlen(v), "%", 2); }
        slider("Volume", 21, vk, S_VOL, vk < 0 ? "" : v);
        if (nouts > 1) choices("Output", outs, nouts, osel, S_OUT);   /* (a monitor with sound) */
    }
}
static void sec_keyboard(void)
{
    heading("Keyboard");
    static const char *ln[3] = { "Off", "Low", "High" };
    const char *cn[KBL_NCOL];
    int ck = -1;
    for (int i = 0; i < KBL_NCOL; i++) { cn[i] = kcol[i].name; if (kcol[i].rgb == kbl_rgb) ck = i; }
    choices("Light", ln, 3, kbl, S_KBL);
    choices("Colour", cn, KBL_NCOL, ck, S_KBLC);
}
static void sec_power(void)
{
    char t[64], *p;
    heading("Power");
    acpi_status_t *b = &atlas_power;
    p = t;
    if (!(b->flags & ACPI_BAT)) strlcpy(p, "No battery.", 12);
    else {
        p += num(p, b->percent); p += strlcpy(p, b->flags & ACPI_CHARGING ? "%, charging" : b->flags & ACPI_AC ? "%, on AC" : "%", 12);
        if (b->minutes >= 0) { p += strlcpy(p, " (", 3); p += num(p, b->minutes / 60); *p++ = ':'; *p++ = '0' + b->minutes % 60 / 10;
                               *p++ = '0' + b->minutes % 10; strlcpy(p, b->flags & ACPI_CHARGING ? " to full)" : " left)", 10); }
    }
    row_label("Battery");
    if (fits(42)) label(cx, cy + 10, t, 2, C_TXT);
    cy += ROW;
    static const char *ln[2] = { "Screen off", "Sleep" };
    if (b->flags & ACPI_LID) choices("Lid closed", ln, (b->flags & ACPI_S3) ? 2 : 1, atlas_lid_sleep, S_LID);
}
static void sec_network(void)
{
    heading("Network");
    if (!wifi_have) {
        row_label("Wi-Fi");
        if (fits(42)) label(cx, cy + 10, "No Wi-Fi on this machine.", 2, C_TXT);
        cy += ROW;
    } else {
        static const char *st_name[] = { "off", "idle", "scanning", "joining", "connected", "failed" };
        char s[96], *p = s;
        if (wstat.state == WIFI_UP) { p += strlcpy(p, "Connected to ", 14); p += strlcpy(p, wstat.ssid, 33);
            p += strlcpy(p, " (", 3); p += num(p, wstat.rssi); strlcpy(p, " dBm)", 6); }
        else { p += strlcpy(p, "Wi-Fi: ", 8); strlcpy(p, wstat.state <= WIFI_FAILED ? st_name[wstat.state] : "?", 12); }
        row_label("Status");
        if (fits(42)) label(cx, cy + 10, s, 2, C_TXT);
        cy += ROW;
        if (fits(42)) { int x = pill(cx, cy, "Scan", 0, H_SET, S_WSCAN);
            if (atlas_debug) say("atlas: dbg set %d at %d %d\n", S_WSCAN, x - 40, cy + 21); }
        cy += ROW;
        if (wifi_n) {
            static const char *names[WIFI_MAXNET];
            for (int i = 0; i < wifi_n; i++) names[i] = wnets[i].ssid[0] ? wnets[i].ssid : "(hidden)";
            choices("Networks", names, wifi_n, wifi_sel, S_WNET);
        }
        if (wifi_sel >= 0 && wifi_sel < wifi_n && wnets[wifi_sel].security == WIFI_WPA2)
            text_field("Passphrase", F_WPASS, 1, "the network's password");
        if (fits(42)) {
            int x = pill(cx, cy, "Join", 1, H_SET, S_WJOIN);
            x = pill(x + 10, cy, "Forget", 0, H_SET, S_WFORGET);
            if (atlas_debug) { say("atlas: dbg set %d at %d %d\n", S_WJOIN, cx + 30, cy + 21);
                say("atlas: dbg set %d at %d %d\n", S_WFORGET, x - 50, cy + 21); }
        }
        cy += ROW;
    }
}
static void sec_bluetooth(void)
{
    heading("Bluetooth");
    if (!bt_have) {
        row_label("Bluetooth");
        if (fits(42)) label(cx, cy + 10, "No Bluetooth on this machine.", 2, C_TXT);
        cy += ROW;
    } else {
        static const char *onoff[2] = { "Off", "On" };
        char s[120], *p = s;
        choices("Bluetooth", onoff, 2, bst.state == BTS_OFF ? 0 : bst.state == BTS_ON ? 1 : -1, S_BPOW);
        p += strlcpy(p, bst.state == BTS_STARTING ? "Starting... " : bst.state == BTS_FAILED ? "Failed: " : "", 16);
        p += strlcpy(p, bst.state == BTS_FAILED ? bst.why : bst.chip, 64);
        if (bst.scanning) strlcpy(p, ", scanning...", 16);
        row_label("Controller");
        if (fits(42)) label(cx, cy + 10, s, 2, C_TXT);
        cy += ROW;
        const char *who = "the device";
        for (int i = 0; i < bt_n; i++) if (!memcmp(bdev[i].addr, bst.pair_addr, 6) && bdev[i].name[0]) who = bdev[i].name;
        p = s; s[0] = 0;
        if (bst.pair == BTP_CONFIRM || bst.pair == BTP_PASSKEY) {
            p += strlcpy(p, bst.pair == BTP_CONFIRM ? "Does " : "Type ", 8);
            if (bst.pair == BTP_CONFIRM) { p += strlcpy(p, who, 33); p += strlcpy(p, " show ", 8); }
            *p++ = (char)('0' + bst.code / 100000 % 10); *p++ = (char)('0' + bst.code / 10000 % 10); *p++ = (char)('0' + bst.code / 1000 % 10);
            *p++ = (char)('0' + bst.code / 100 % 10); *p++ = (char)('0' + bst.code / 10 % 10); *p++ = (char)('0' + bst.code % 10);
            if (bst.pair == BTP_CONFIRM) strlcpy(p, "?", 2);
            else { p += strlcpy(p, " on ", 5); p += strlcpy(p, who, 33); strlcpy(p, ", then Enter.", 16); }
        } else if (bst.pair == BTP_BUSY) strlcpy(s, "Pairing...", 16);
        else if (bst.pair == BTP_DONE) { p += strlcpy(p, "Paired with ", 14); strlcpy(p, who, 33); }
        else if (bst.pair == BTP_FAILED) { p += strlcpy(p, "Pairing failed: ", 18); strlcpy(p, bst.why, 64); }
        if (s[0]) {
            row_label("Pairing");
            if (fits(42)) label(cx, cy + 10, s, 2, bst.pair == BTP_FAILED ? C_ERR : C_TXT);
            cy += ROW;
            if (bst.pair == BTP_CONFIRM && fits(42)) { int x = pill(cx, cy, "Yes", 1, H_SET, S_BYES); pill(x + 10, cy, "No", 0, H_SET, S_BNO); cy += ROW; }
        }
        if (fits(42)) { int x = pill(cx, cy, "Scan", 0, H_SET, S_BSCAN);
            if (atlas_debug) say("atlas: dbg set %d at %d %d\n", S_BSCAN, x - 40, cy + 21); }
        cy += ROW;
        if (bt_n) {
            static char lbl[BT_MAXDEV][48];
            static const char *names[BT_MAXDEV];
            for (int i = 0; i < bt_n; i++) {
                p = lbl[i] + strlcpy(lbl[i], bdev[i].name[0] ? bdev[i].name : "(no name)", 33);
                strlcpy(p, bdev[i].flags & (BTF_INPUT | BTF_AUDIO) ? " (in use)" : bdev[i].flags & BTF_BONDED ? " (paired)" : "", 12);
                names[i] = lbl[i];
            }
            choices("Devices", names, bt_n, bt_sel, S_BDEV);
        }
        if (bt_sel >= 0 && fits(42)) {
            int x = pill(cx, cy, "Pair", 1, H_SET, S_BPAIR), on = bdev[bt_sel].flags & BTF_CONNECTED;
            x = pill(x + 10, cy, "Forget", 0, H_SET, S_BFORGET);
            if (bdev[bt_sel].flags & BTF_BONDED && !bdev[bt_sel].type) pill(x + 10, cy, on ? "Disconnect" : "Connect", 0, H_SET, S_BCONN);
        }
        if (bt_sel >= 0) cy += ROW;
    }
}
static void sec_firewall(void)
{
    char t[96], *p;
    heading("Firewall");
    if (!fw_have) {
        row_label("Firewall");
        if (fits(42)) label(cx, cy + 10, "The network server does not answer.", 2, C_TXT);
        cy += ROW;
        return;
    }
    static const char *onoff[2] = { "Off", "On" }, *pings[2] = { "Not answered", "Answered" };
    choices("Firewall", onoff, 2, fwst.on, S_FWON);
    if (fits(30)) label(cx, cy - 6, fwst.on ? "In: blocked unless a rule allows it. Out: allowed unless a rule blocks it."
                                           : "Off: everything comes in and goes out.", 2, C_DIM);
    cy += 40;
    choices("Pings", pings, 2, fwst.ping, S_FWPING);
    if (fwst.nrules) {
        static const char *names[NET_FW_MAX];
        for (int i = 0; i < fwst.nrules; i++) names[i] = frule[i];
        choices("Rules", names, fwst.nrules, fw_sel, S_FWRULE);
        if (fw_sel >= 0) {
            if (fits(42)) { int x = pill(cx, cy, "Remove", 0, H_SET, S_FWDEL);
                if (atlas_debug) say("atlas: dbg set %d at %d %d\n", S_FWDEL, x - 50, cy + 21); }
            cy += ROW;
        }
    } else {
        row_label("Rules");
        if (fits(42)) label(cx, cy + 10, "None.", 2, C_TXT);
        cy += ROW;
    }
    static const char *acts[2] = { "Block", "Allow" }, *dirs[2] = { "In", "Out" }, *protos[3] = { "TCP", "UDP", "Any" };
    choices("New rule", acts, 2, fw_allow, S_FWACT);
    choices("", dirs, 2, fw_out, S_FWDIR);
    choices("", protos, 3, fw_proto, S_FWPROTO);
    text_field("Port", F_FWPORT, 0, "22, or 6000-6010; empty: any");
    text_field(fw_out ? "To" : "From", F_FWADDR, 0, "192.168.1.7 or 192.168.1.0/24; empty: any");
    if (atlas_uid() != 0) text_field("Root's password", F_ROOTPW, 1, "needed to change the firewall");
    if (fits(42)) {
        int ax = pill(cx, cy, "Add", 1, H_SET, S_FWADD);
        if (atlas_debug) say("atlas: dbg set %d at %d %d\n", S_FWADD, cx + 30, cy + 21);
        if (msg[0]) dl_text(ax + 20, cy + 10, msg, strlen(msg), SF(2), msg_err ? C_ERR : C_ACCT, ax, cy, X1 - 20, cy + 42);
    }
    cy += ROW;
    p = t; p += strlcpy(p, "Blocked: ", 10); p += num(p, (long)fwst.blocked_in); p += strlcpy(p, " in, ", 6);
    p += num(p, (long)fwst.blocked_out); strlcpy(p, " out", 5);
    row_label("Blocked");
    if (fits(42)) label(cx, cy + 10, t + 9, 2, C_TXT);
    cy += 44;
    for (int i = 0; i < fwst.nhits && i < 4; i++) {
        net_fwhit_t *h = &fwst.hit[i];
        char d[20];
        p = t;
        if (h->time) { date_str(h->time * 1000000000LL, d); p += strlcpy(p, d + 11, 6); *p++ = ' '; }
        p += strlcpy(p, h->out ? "out to " : "in from ", 9);
        for (int k = 3; k >= 0; k--) { p += num(p, h->ip >> (8 * k) & 255); if (k) *p++ = '.'; }
        p += strlcpy(p, h->proto == NET_FW_PING ? ", ping" : h->proto == NET_TCP ? ", TCP " : ", UDP ", 8);
        if (h->proto != NET_FW_PING) p += num(p, h->port);
        *p = 0;
        if (fits(30)) label(cx, cy, t, 2, C_DIM);
        cy += 32;
    }
    cy += 10;
}
static void sec_vpn(void)
{
    char t[160], *p = t;
    heading("VPN");
    row_label("Tunnel");
    if (vst.pid) { p += strlcpy(p, vst.name, 33); p += strlcpy(p, ": ", 3); strlcpy(p, vst.state, 97); }
    else strlcpy(t, "Not connected.", sizeof t);
    int bad = vst.pid && !memcmp(vst.state, "error", 5);
    if (fits(42)) dl_text(cx, cy + 10, t, strlen(t), SF(2), bad ? C_ERR : C_TXT, cx, cy, X1 - 20, cy + 42);
    cy += vst.ip ? 40 : ROW;
    if (vst.ip) {                                        /* its address, what goes through it, the traffic */
        int all = 0;
        for (int i = 0; i < vst.nroutes && i < 16; i++) all |= !vst.route[i][1];
        p = t;
        for (int k = 3; k >= 0; k--) { p += num(p, vst.ip >> (8 * k) & 255); if (k) *p++ = '.'; }
        p += strlcpy(p, all ? ", all traffic. In " : ", its networks only. In ", 28);
        p += num(p, (long)(vst.rx_bytes / 1000)); p += strlcpy(p, " KB, out ", 10);
        p += num(p, (long)(vst.tx_bytes / 1000)); strlcpy(p, " KB.", 5);
        if (fits(30)) label(cx, cy, t, 2, C_DIM);
        cy += 44;
    }
    if (vn) {
        static const char *names[NVPN];
        for (int i = 0; i < vn; i++) names[i] = vname[i];
        choices("Connections", names, vn, vsel, S_VSEL);
        if (vsel >= 0) {
            if (vkind[vsel] == NET_TUN_OVPN) {
                text_field("User", F_VUSER, 0, "only if the server asks (then kept)");
                text_field("Password", F_VPASS, 1, 0);
            }
            if (fits(42)) {
                int on = vst.pid && !strcmp(vst.name, vname[vsel]) && !bad;    /* (in one place: nothing moves) */
                int x = pill(cx, cy, on ? "Disconnect" : "Connect", !on, H_SET, on ? S_VDOWN : S_VUP);
                int y = pill(x + 10, cy, "Remove", 0, H_SET, S_VDEL);
                if (atlas_debug) { say("atlas: dbg set %d at %d %d\n", on ? S_VDOWN : S_VUP, cx + 40, cy + 21);
                    say("atlas: dbg set %d at %d %d\n", S_VDEL, y - 40, cy + 21); }
            }
            cy += ROW;
        }
    }
    text_field("Add a file", F_VFILE, 0, "~/office.conf (WireGuard) or .ovpn (OpenVPN)");
    if (atlas_uid() != 0) text_field("Root's password", F_ROOTPW, 1, "needed for all of these");
    if (fits(42)) {
        int ax = pill(cx, cy, "Add", !vn, H_SET, S_VADD);
        if (atlas_debug) say("atlas: dbg set %d at %d %d\n", S_VADD, cx + 30, cy + 21);
        if (msg[0]) dl_text(ax + 20, cy + 10, msg, strlen(msg), SF(2), msg_err ? C_ERR : C_ACCT, ax, cy, X1 - 20, cy + 42);
    }
    cy += ROW;
}
static void sec_assistant(void)
{
    char t[64];
    heading("Assistant");
    static const char *where[2] = { "On this computer", "Online (OpenAI API)" };
    choices("Model", where, 2, remote, S_SIA);
    if (remote) {
        text_field("Server URL", F_URL, 0, "https://api.openai.com/v1");
        text_field("Model name", F_MODEL, 0, "gpt-4o-mini");
        text_field("API key", F_KEY, 1, key_set ? "(kept: type to replace)" : "(none)");
    }
    if (atlas_uid() != 0) text_field("Root's password", F_ROOTPW, 1, "needed to change the model");
    if (fits(42)) {
        int ax = pill(cx, cy, "Apply", 1, H_SET, S_APPLY);
        if (atlas_debug) say("atlas: dbg set %d at %d %d\n", S_APPLY, cx + 40, cy + 21);
        if (msg[0]) dl_text(ax + 20, cy + 10, msg, strlen(msg), SF(2), msg_err ? C_ERR : C_ACCT, ax, cy, X1 - 20, cy + 42);
    }
    cy += ROW;
    panel_status(t, sizeof t);
    if (fits(30)) label(lx, cy, t, 2, C_DIM);
    cy += 40;
}
enum { P_SCREEN, P_LOOK, P_MOUSE, P_SOUND, P_KEYBOARD, P_POWER, P_NETWORK, P_FIREWALL, P_VPN, P_BLUETOOTH, P_ASSISTANT, NPAGE };
static const struct { const char *name; void (*draw)(void); } pages[NPAGE] = {
    { "Screen", sec_screen }, { "Look", sec_look }, { "Mouse", sec_mouse }, { "Sound", sec_sound },
    { "Keyboard", sec_keyboard }, { "Power", sec_power }, { "Network", sec_network },
    { "Firewall", sec_firewall }, { "VPN", sec_vpn }, { "Bluetooth", sec_bluetooth }, { "Assistant", sec_assistant },
};
static int page_shown(int i)             /* (a keyboard light the USB server drives; a laptop) */
{
    return i == P_KEYBOARD ? kbl >= 0 : i == P_POWER ? (atlas_power.flags & (ACPI_BAT | ACPI_LID)) != 0 : 1;
}

void settings_draw(int x0, int y0, int x1, int y1, int focused)
{
    (void)focused;
    X0 = x0; Y0 = y0; X1 = x1; Y1 = y1;
    dl_rect(x0 + 2, y0 + TOP, x1 - 2, y1 - 2, 0, C_PANEL);
    hitbox(x0, y0 + TOP, x1, y1, H_SET, S_BODY);
    paged = x1 - x0 >= 720;
    if (!paged) {                                        /* narrow: every section, its labels above its rows */
        lx = cx = x0 + 24;
        cy = y0 + TOP + 4 - scroll;
        for (int i = 0; i < NPAGE; i++) if (page_shown(i)) pages[i].draw();
    } else {
        int sx1 = x0 + 2 + SBW, y = y0 + TOP + 16;      /* the sidebar: the sections, the chosen one lit */
        dl_rect(sx1, y0 + TOP, sx1 + 1, y1 - 2, 0, C_LINE);
        if (!page_shown(page)) page = P_SCREEN;
        for (int i = 0; i < NPAGE && y + 40 <= y1 - 6; i++) {
            if (!page_shown(i)) continue;
            if (i == page) {
                dl_rect(x0 + 12, y, sx1 - 12, y + 40, 10, C_TERM);
                dl_rect(x0 + 12, y + 10, x0 + 16, y + 30, 2, C_ACC);
                for (int b = 0; b < 2; b++) dl_text(x0 + 30 + b, y + 9, pages[i].name, strlen(pages[i].name), SF(2), C_TXT, 0, 0, SW, SH);   /* (bold) */
            } else label(x0 + 30, y + 9, pages[i].name, 2, C_TXT);
            hitbox(x0 + 12, y, sx1 - 12, y + 40, H_SET, S_PAGE + i);
            if (atlas_debug) say("atlas: dbg set %d at %d %d\n", S_PAGE + i, (x0 + sx1) / 2, y + 20);
            y += 44;
        }
        int kx0 = sx1 + 24, kx1 = x1 - 24;              /* the card: the section's rows */
        lx = kx0 + 22; cx = kx1 - kx0 >= 660 ? lx + 190 : lx;
        X1 = kx1;
        cy = y0 + TOP + 20 - scroll;
        if (fits(30)) title(kx0 + 4, pages[page].name);
        cy += 54;
        int c0 = cy;
        dry = 1; pages[page].draw(); dry = 0;
        int ky0 = c0 - 20 > y0 + TOP ? c0 - 20 : y0 + TOP, ky1 = cy + 4 < y1 - 2 ? cy + 4 : y1 - 2;
        if (ky1 > ky0) { dl_rect(kx0, ky0, kx1, ky1, 14, C_TERM); dl_frame(kx0, ky0, kx1, ky1, 14, 1, C_LINE); }
        cy = c0;
        pages[page].draw();
        cy += 24;
    }
    int bottom = cy + scroll - (y1 - 6);                 /* how far it may scroll */
    if (scroll > 0 && bottom < scroll) scroll = bottom > 0 ? bottom : 0;
}

void settings_wheel(int w)
{
    scroll += w * 54;
    if (scroll < 0) scroll = 0;
}

int settings_click(int kind, int arg)
{
    if (kind != H_SET) return 0;
    if (arg >= S_SIZE && arg < S_SIZE + NSIZE) set_size(sizes[arg - S_SIZE][0], sizes[arg - S_SIZE][1]);
    else if (arg == S_SIZE + NSIZE) set_size(nat[0], nat[1]);
    else if (arg >= S_BRIGHT && arg < S_BRIGHT + 5) set_bright(brights[arg - S_BRIGHT]);
    else if (arg >= S_LID && arg < S_LID + 2) {
        const char *kv[1] = { (atlas_lid_sleep = arg - S_LID) ? "lid=sleep" : "lid=off" };
        conf_set("/etc/display.conf", kv, 1);
    }
    else if (arg == S_KEEP) keep();
    else if (arg == S_BACK) { gen++; settings_revert(); back.on = 0; }
    else if (arg >= S_SPEED && arg < S_SPEED + 4) { int s, w, r; atlas_mouse_get(&s, &w, &r); atlas_mouse(speeds[arg - S_SPEED], w, r); }
    else if (arg >= S_HAND && arg < S_HAND + 2) { int s, w, r; atlas_mouse_get(&s, &w, &r); atlas_mouse(s, arg - S_HAND, r); }
    else if (arg >= S_WHEEL && arg < S_WHEEL + 2) { int s, w, r; atlas_mouse_get(&s, &w, &r); atlas_mouse(s, w, arg - S_WHEEL); }
    else if (arg >= S_ZOOM && arg < S_ZOOM + NZOOM) atlas_zoom(zooms[arg - S_ZOOM]);
    else if (arg >= S_NIGHT && arg < S_NIGHT + 3) atlas_look(arg - S_NIGHT);
    else if (arg >= S_VOL && arg < S_VOL + 21) vol = audio_vol(arg > S_VOL ? 5 * (arg - S_VOL) : AUDIO_MUTE | (vol < 0 ? 80 : vol & 0xFF));
    else if (arg >= S_PAGE && arg < S_PAGE + NPAGE) { page = arg - S_PAGE; scroll = 0; field = -1; msg[0] = 0; if (page == P_FIREWALL) fw_call(0); if (page == P_VPN) vpn_refresh(); }
    else if (arg >= S_OUT && arg < S_OUT + nouts) audio_call(AUDIO_OUT, arg - S_OUT);
    else if (arg >= S_KBL && arg < S_KBL + 3) kbl_set(arg - S_KBL, kbl_rgb);
    else if (arg >= S_KBLC && arg < S_KBLC + KBL_NCOL) kbl_set(kbl > 0 ? kbl : KBL_HIGH, kcol[arg - S_KBLC].rgb);
    else if (arg >= S_SIA && arg < S_SIA + 2) { remote = arg - S_SIA; msg[0] = 0; }
    else if (arg >= S_FIELD && arg < S_FIELD + NF) field = arg - S_FIELD;
    else if (arg == S_WSCAN) wifi_scan();
    else if (arg >= S_WNET && arg < S_WNET + wifi_n) { wifi_sel = arg - S_WNET; wipe(fields[F_WPASS], sizeof fields[0]); msg[0] = 0; }
    else if (arg == S_WJOIN) wifi_join();
    else if (arg == S_WFORGET) wifi_forget();
    else if (arg >= S_BPOW && arg < S_BPOW + 2) bt_do(BT_POWER, arg - S_BPOW, -1, arg > S_BPOW ? "Bluetooth on." : "Bluetooth off.");
    else if (arg == S_BSCAN) bt_do(BT_SCAN, 0, -1, "Scanning for 10 s...");
    else if (arg >= S_BDEV && arg < S_BDEV + bt_n) { bt_sel = arg - S_BDEV; msg[0] = 0; }
    else if (arg == S_BPAIR && bt_sel >= 0) bt_do(BT_PAIR, 0, bt_sel, "Pairing...");
    else if (arg == S_BFORGET && bt_sel >= 0) bt_do(BT_FORGET, 0, bt_sel, "Forgotten.");
    else if (arg == S_BCONN && bt_sel >= 0) { int on = !(bdev[bt_sel].flags & BTF_CONNECTED); bt_do(BT_CONNECT, on, bt_sel, on ? "Connecting..." : "Disconnected."); }
    else if (arg == S_BYES || arg == S_BNO) bt_do(BT_CONFIRM, arg == S_BYES, -1, arg == S_BYES ? "Confirmed." : "Refused.");
    else if (arg >= S_FWON && arg < S_FWON + 2) fw_toggle(&fwst.on, arg - S_FWON, arg > S_FWON ? "Firewall on." : "Firewall off.");
    else if (arg >= S_FWPING && arg < S_FWPING + 2) fw_toggle(&fwst.ping, arg - S_FWPING, arg > S_FWPING ? "Pings answered." : "Pings not answered.");
    else if (arg >= S_FWACT && arg < S_FWACT + 2) fw_allow = arg - S_FWACT;
    else if (arg >= S_FWDIR && arg < S_FWDIR + 2) fw_out = arg - S_FWDIR;
    else if (arg >= S_FWPROTO && arg < S_FWPROTO + 3) fw_proto = arg - S_FWPROTO;
    else if (arg >= S_FWRULE && arg < S_FWRULE + fwst.nrules) { fw_sel = arg - S_FWRULE == fw_sel ? -1 : arg - S_FWRULE; msg[0] = 0; }
    else if (arg == S_FWADD) fw_add();
    else if (arg == S_FWDEL) fw_remove();
    else if (arg >= S_VSEL && arg < S_VSEL + vn) { vsel = arg - S_VSEL; msg[0] = 0; fields[F_VUSER][0] = 0; wipe(fields[F_VPASS], sizeof fields[0]); vpn_refresh(); }
    else if (arg == S_VUP) vpn_connect();
    else if (arg == S_VDOWN) vpn_disconnect();
    else if (arg == S_VDEL) vpn_remove();
    else if (arg == S_VADD) vpn_add();
    else if (arg == S_APPLY) apply_sia();
    else if (arg == S_BODY) field = -1;
    return 1;
}

static int field_shown(int f)            /* (on the page shown, when paged) */
{
    if (f == F_ROOTPW) return atlas_uid() != 0 && (!paged || page == P_ASSISTANT || page == P_FIREWALL || page == P_VPN);
    if (f <= F_KEY) return remote && (!paged || page == P_ASSISTANT);
    if (f == F_WPASS) return wifi_sel >= 0 && (!paged || page == P_NETWORK);
    if (f == F_VUSER || f == F_VPASS) return vsel >= 0 && vkind[vsel] == NET_TUN_OVPN && (!paged || page == P_VPN);
    return !paged || page == (f == F_VFILE ? P_VPN : P_FIREWALL);
}

/* Keys: typing goes to the field in focus; Tab: the next field; Enter: Apply. */
int settings_key(int c)
{
    if (field < 0) return 0;
    char *f = fields[field];
    size_t n = strlen(f);
    if (c == '\t') {                                    /* the next field shown (if any other) */
        for (int k = 0; k < NF; k++) {
            field = (field + 1) % NF;
            if (field_shown(field)) break;
        }
    }
    else if (c == 27) field = -1;
    else if (c == '\n') { if (field == F_WPASS) wifi_join(); else if (field == F_VFILE) vpn_add(); else if (field >= F_VUSER) vpn_connect();
                         else if (field >= F_FWPORT) fw_add();
                         else if (field == F_ROOTPW && (page == P_FIREWALL || page == P_VPN)) field = -1; else apply_sia(); }
    else if (c == '\b') { if (n) f[n - 1] = 0; }
    else if (c >= 32 && c < 127 && n + 1 < sizeof fields[0]) { f[n] = c; f[n + 1] = 0; }
    else return 0;
    return 1;
}
