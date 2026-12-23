/*
 * wg.c - WireGuard (the whitepaper, www.wireguard.com/papers/wireguard.pdf),
 * as a client of one server ("peer"):
 *
 *   us ── initiation (148 bytes) ──►  server     Noise IKpsk2: our static and
 *      ◄── response (92 bytes) ─────             ephemeral X25519 keys, its
 *   both: two ChaCha20-Poly1305 keys             static key, the preshared key
 *   us ── data (type 4: index, counter, sealed packet) ──► and back
 *
 * Keys last 2 minutes (a new handshake then, when sending); a handshake not
 * answered is sent again every 5 s; with nothing to send, a keepalive (an
 * empty data packet) answers what came within 10 s, and goes every
 * PersistentKeepalive seconds if the file asks. A server under load answers
 * with a cookie (XChaCha20-Poly1305) that our next initiation carries
 * (mac2). Packets that come back are checked against a 64-packet replay
 * window and must come from an address the server may send from (its
 * AllowedIPs).
 *
 * Part of SIEOS. (c) Olivier Moulin. SPDX-License-Identifier: GPL-3.0-only
 */
#include "vpn.h"

#define REKEY_AFTER_TIME   120000             /* ms */
#define REJECT_AFTER_TIME  180000
#define REKEY_TIMEOUT      5000
#define KEEPALIVE_TIMEOUT  10000

typedef struct {
    int live;
    uint32_t local, remote;                    /* the indexes: ours, the server's */
    aead_t send, recv;
    uint64_t sent, rmax, rbits;                /* the next counter; the replay window */
    int64_t born;
} kp_t;
static kp_t cur, prev;
static struct {
    int on;
    uint32_t local;
    uint8_t epriv[32], h[32], ck[32], mac1[16];
    int64_t sent, first;
} hs;
static uint8_t spriv[32], spub[32], rpub[32], psk[32], ss[32];
static uint8_t mac1_r[32], mac1_i[32], cookie_key[32], cookie[16];
static int64_t cookie_at, last_sent, last_recv, last_data_sent, last_data_recv;
static uint32_t srv;
static uint16_t srvport;
static long sock;
static int up;
static struct { uint16_t n; uint8_t p[1500]; } waiting[16];   /* packets before the first keys */
static int nwaiting;

/* ---- The Noise pieces over BLAKE2s. */
static void hash2(uint8_t out[32], const void *a, size_t an, const void *b, size_t bn)
{
    blake2s_t s;
    blake2s_init(&s, 32, 0, 0);
    blake2s_update(&s, a, an);
    blake2s_update(&s, b, bn);
    blake2s_final(&s, out);
}
static void mix(uint8_t h[32], const void *d, size_t n) { hash2(h, h, 32, d, n); }
/* HKDF: out1..out3 (each 32 bytes, 0: not wanted) from key and input */
static void kdf(uint8_t *o1, uint8_t *o2, uint8_t *o3, const uint8_t key[32], const void *in, size_t n)
{
    uint8_t t0[32], t[33];
    hmac_blake2s(t0, key, 32, in, n);
    t[0] = 1;
    hmac_blake2s(t, t0, 32, t, 1);
    if (o2 || o3) {
        uint8_t t1[32];
        memcpy(t1, t, 32);
        t[32] = 2;
        hmac_blake2s(t, t0, 32, t, 33);
        if (o3) { uint8_t t2[33]; memcpy(t2, t, 32); t2[32] = 3; hmac_blake2s(o3, t0, 32, t2, 33); }
        if (o2) memcpy(o2, t, 32);
        memcpy(t, t1, 32);
    }
    if (o1) memcpy(o1, t, 32);
    wipe(t0, 32); wipe(t, 33);
}
static void nonce(uint8_t n[12], uint64_t ctr)
{
    memset(n, 0, 4);
    ple32(n + 4, (uint32_t)ctr); ple32(n + 8, (uint32_t)(ctr >> 32));
}
static void seal(const uint8_t key[32], uint64_t ctr, const uint8_t *ad, size_t adn, const void *in, size_t n, uint8_t *out)
{
    aead_t a; uint8_t no[12];
    aead_init(&a, AEAD_CHACHA20_POLY1305, key);
    nonce(no, ctr);
    aead_seal(&a, no, ad, adn, in, n, out);
    wipe(&a, sizeof a);
}
static int open_(const uint8_t key[32], uint64_t ctr, const uint8_t *ad, size_t adn, const uint8_t *in, size_t n, uint8_t *out)
{
    aead_t a; uint8_t no[12];
    aead_init(&a, AEAD_CHACHA20_POLY1305, key);
    nonce(no, ctr);
    int r = aead_open(&a, no, ad, adn, in, n, out);
    wipe(&a, sizeof a);
    return r;
}

/* HChaCha20 (draft-irtf-cfrg-xchacha): XChaCha20-Poly1305's subkey. */
#define ROTL(x, n) ((x) << (n) | (x) >> (32 - (n)))
#define QR(a, b, c, d) (a += b, d = ROTL(d ^ a, 16), c += d, b = ROTL(b ^ c, 12), a += b, d = ROTL(d ^ a, 8), c += d, b = ROTL(b ^ c, 7))
static void hchacha(uint8_t out[32], const uint8_t key[32], const uint8_t n[16])
{
    uint32_t x[16] = { 0x61707865, 0x3320646e, 0x79622d32, 0x6b206574 };
    for (int i = 0; i < 8; i++) x[4 + i] = le32(key + 4 * i);
    for (int i = 0; i < 4; i++) x[12 + i] = le32(n + 4 * i);
    for (int r = 0; r < 10; r++) {
        QR(x[0], x[4], x[8], x[12]); QR(x[1], x[5], x[9], x[13]); QR(x[2], x[6], x[10], x[14]); QR(x[3], x[7], x[11], x[15]);
        QR(x[0], x[5], x[10], x[15]); QR(x[1], x[6], x[11], x[12]); QR(x[2], x[7], x[8], x[13]); QR(x[3], x[4], x[9], x[14]);
    }
    for (int i = 0; i < 4; i++) { ple32(out + 4 * i, x[i]); ple32(out + 16 + 4 * i, x[12 + i]); }
}

static void send_raw(const uint8_t *m, size_t n)
{
    tun_sendto(sock, srv, srvport, m, n);
    last_sent = ms_now();
}

/* TAI64N: the time, so the server can refuse an old initiation sent again. */
static void tai64n(uint8_t t[12])
{
    int64_t ns = sys_time(0);
    uint64_t s = 0x400000000000000aULL + (uint64_t)(ns / 1000000000);
    pbe32(t, (uint32_t)(s >> 32)); pbe32(t + 4, (uint32_t)s); pbe32(t + 8, (uint32_t)(ns % 1000000000));
}

/* ---- The handshake. */
static void initiate(void)
{
    uint8_t m[148], k[32], dh[32], t[12];
    int64_t now = ms_now();
    memset(m, 0, sizeof m);
    m[0] = 1;
    sys_random(&hs.local, 4);
    ple32(m + 4, hs.local);
    blake2s(hs.ck, 32, 0, 0, "Noise_IKpsk2_25519_ChaChaPoly_BLAKE2s", 37);
    hash2(hs.h, hs.ck, 32, "WireGuard v1 zx2c4 Jason@zx2c4.com", 34);
    mix(hs.h, rpub, 32);
    sys_random(hs.epriv, 32);
    x25519_base(m + 8, hs.epriv);
    kdf(hs.ck, 0, 0, hs.ck, m + 8, 32);
    mix(hs.h, m + 8, 32);
    x25519(dh, hs.epriv, rpub);
    kdf(hs.ck, k, 0, hs.ck, dh, 32);
    seal(k, 0, hs.h, 32, spub, 32, m + 40);
    mix(hs.h, m + 40, 48);
    kdf(hs.ck, k, 0, hs.ck, ss, 32);
    tai64n(t);
    seal(k, 0, hs.h, 32, t, 12, m + 88);
    mix(hs.h, m + 88, 28);
    blake2s(m + 116, 16, mac1_r, 32, m, 116);
    memcpy(hs.mac1, m + 116, 16);
    if (cookie_at && now - cookie_at < 120000) blake2s(m + 132, 16, cookie, 16, m, 132);
    if (!hs.on) hs.first = now;
    hs.on = 1; hs.sent = now;
    send_raw(m, sizeof m);
    wipe(k, 32); wipe(dh, 32);
}

static void send_data(const uint8_t *p, size_t n);
static void response(const uint8_t *m, size_t n)
{
    uint8_t mac[16], ck[32], h[32], dh[32], t[32], k[32], ks[32], kr[32];
    if (n != 92 || !hs.on || le32(m + 8) != hs.local) return;
    blake2s(mac, 16, mac1_i, 32, m, 60);
    if (!ct_equal(mac, m + 60, 16)) return;
    memcpy(ck, hs.ck, 32); memcpy(h, hs.h, 32);
    kdf(ck, 0, 0, ck, m + 12, 32);
    mix(h, m + 12, 32);
    x25519(dh, hs.epriv, m + 12); kdf(ck, 0, 0, ck, dh, 32);
    x25519(dh, spriv, m + 12); kdf(ck, 0, 0, ck, dh, 32);
    kdf(ck, t, k, ck, psk, 32);
    mix(h, t, 32);
    if (open_(k, 0, h, 32, m + 44, 16, dh)) { say("a response that does not fit (another key?)"); return; }
    kdf(ks, kr, 0, ck, "", 0);
    prev = cur;
    memset(&cur, 0, sizeof cur);
    cur.live = 1; cur.local = hs.local; cur.remote = le32(m + 4); cur.born = ms_now();
    aead_init(&cur.send, AEAD_CHACHA20_POLY1305, ks);
    aead_init(&cur.recv, AEAD_CHACHA20_POLY1305, kr);
    hs.on = 0;
    wipe(&hs, sizeof hs); wipe(ck, 32); wipe(dh, 32); wipe(k, 32); wipe(ks, 32); wipe(kr, 32);
    last_recv = ms_now();
    if (!up) up = 1;                               /* (wg_run routes into the tunnel now) */
    send_data(0, 0);                               /* the server may send once it has heard us */
    for (int i = 0; i < nwaiting; i++) send_data(waiting[i].p, waiting[i].n);
    nwaiting = 0;
}

static void cookie_reply(const uint8_t *m, size_t n)
{
    uint8_t sub[32], no[12] = { 0 };
    if (n != 64 || !hs.on || le32(m + 4) != hs.local) return;
    hchacha(sub, cookie_key, m + 8);
    memcpy(no + 4, m + 24, 8);
    aead_t a;
    aead_init(&a, AEAD_CHACHA20_POLY1305, sub);
    if (!aead_open(&a, no, hs.mac1, 16, m + 32, 32, cookie)) { cookie_at = ms_now(); say("the server is busy: a cookie"); }
    wipe(&a, sizeof a); wipe(sub, 32);
}

/* ---- Data. */
static void send_data(const uint8_t *p, size_t n)
{
    static uint8_t m[16 + 1500 + 16];
    int64_t now = ms_now();
    if (!cur.live || now - cur.born > REJECT_AFTER_TIME) {
        if (p && n <= 1500 && nwaiting < 16) { waiting[nwaiting].n = (uint16_t)n; memcpy(waiting[nwaiting++].p, p, n); }
        if (!hs.on) initiate();
        return;
    }
    size_t padded = (n + 15) & ~(size_t)15;
    if (padded > (size_t)tun.mtu) padded = n > (size_t)tun.mtu ? n : (size_t)tun.mtu;
    static uint8_t plain[1500];
    if (padded > sizeof plain) return;
    memcpy(plain, p, n);
    memset(plain + n, 0, padded - n);
    m[0] = 4; m[1] = m[2] = m[3] = 0;
    ple32(m + 4, cur.remote);
    uint8_t no[12];
    nonce(no, cur.sent);
    memcpy(m + 8, no + 4, 8);
    cur.sent++;
    aead_seal(&cur.send, no, 0, 0, plain, padded, m + 16);
    send_raw(m, 16 + padded + 16);
    if (n) last_data_sent = now;
    if (now - cur.born > REKEY_AFTER_TIME && !hs.on) initiate();
}

static int replay_ok(kp_t *k, uint64_t c, int mark)
{
    if (c > k->rmax || (!k->rmax && !k->rbits)) {
        if (mark) {
            uint64_t sh = c - k->rmax;
            k->rbits = !k->rmax && !k->rbits ? 1 : sh >= 64 ? 1 : k->rbits << sh | 1;
            k->rmax = c;
        }
        return 1;
    }
    uint64_t d = k->rmax - c;
    if (d >= 64 || k->rbits >> d & 1) return 0;
    if (mark) k->rbits |= 1ULL << d;
    return 1;
}

static void data(const uint8_t *m, size_t n)
{
    static uint8_t plain[2048];
    if (n < 32 || n - 32 > sizeof plain) return;
    uint32_t idx = le32(m + 4);
    kp_t *k = cur.live && idx == cur.local ? &cur : prev.live && idx == prev.local ? &prev : 0;
    if (!k || ms_now() - k->born > REJECT_AFTER_TIME) return;
    uint64_t c = le32(m + 8) | (uint64_t)le32(m + 12) << 32;
    if (!replay_ok(k, c, 0)) return;
    uint8_t no[12];
    nonce(no, c);
    if (aead_open(&k->recv, no, 0, 0, m + 16, n - 16, plain)) return;
    replay_ok(k, c, 1);
    last_recv = ms_now();
    if (n > 32) { last_data_recv = last_recv; tun_put(plain, n - 32); }
}

static void timers(void)
{
    int64_t now = ms_now();
    if (hs.on && now - hs.sent >= REKEY_TIMEOUT) {
        if (now - hs.first > 15000 && (!up || strncmp(tun.state, "no answer", 9)))
            state(up ? "no answer from the server since the last keys" : "no answer from the server (yet)");
        initiate();
    }
    if (!cur.live && !hs.on) initiate();
    if (cur.live && last_data_recv > last_sent && now - last_data_recv >= KEEPALIVE_TIMEOUT && now - last_sent >= KEEPALIVE_TIMEOUT)
        send_data(0, 0);                           /* "we heard you" */
    if (cur.live && last_data_sent > last_recv + KEEPALIVE_TIMEOUT + REKEY_TIMEOUT && !hs.on)
        initiate();                                /* the server went quiet: new keys */
}

/* ---- The file: wg-quick's form. [Interface] PrivateKey, Address, DNS,
 * MTU; [Peer] PublicKey, PresharedKey, Endpoint, AllowedIPs,
 * PersistentKeepalive. The first peer only; IPv4 only. */
static int key(uint8_t k[32], const char *v)
{
    uint8_t b[33];
    return b64(b, sizeof b, v, strlen(v)) == 32 ? (memcpy(k, b, 32), 0) : -1;
}

int wg_parse(conf_t *c, char *text, const char **why)
{
    int sect = 0, peers = 0, haveaddr = 0;
    c->kind = NET_TUN_WG;
    c->mtu = 1420;
    for (char *line = text, *next; line && *line; line = next) {
        next = strchr(line, '\n');
        if (next) *next++ = 0;
        char *h = strchr(line, '#');
        if (h) *h = 0;
        while (*line == ' ' || *line == '\t') line++;
        size_t l = strlen(line);
        while (l && (line[l - 1] == ' ' || line[l - 1] == '\r' || line[l - 1] == '\t')) line[--l] = 0;
        if (!*line) continue;
        if (*line == '[') { sect = !strcmp(line, "[Interface]") ? 1 : !strcmp(line, "[Peer]") ? 2 + peers++ : 9; continue; }
        char *eq = strchr(line, '=');
        if (!eq) { *why = "a line without '='"; return -1; }
        char *k = line, *v = eq + 1;
        *eq = 0;
        for (size_t e = strlen(k); e && (k[e - 1] == ' ' || k[e - 1] == '\t'); ) k[--e] = 0;
        while (*v == ' ' || *v == '\t') v++;
        if (sect == 1) {
            if (!strcmp(k, "PrivateKey")) { if (key(c->priv, v)) { *why = "PrivateKey: not a key"; return -1; } }
            else if (!strcmp(k, "Address") || !strcmp(k, "DNS")) {
                for (char *p = v; *p;) {
                    while (*p == ' ' || *p == ',') p++;
                    uint32_t ip; int bits;
                    if (*k == 'A' && !haveaddr && !vip(p, &ip, &bits)) { c->addr = ip; c->mask = mask_of(bits); haveaddr = 1; }
                    if (*k == 'D' && !vip(p, &ip, 0)) { if (!c->dns[0]) c->dns[0] = ip; else if (!c->dns[1]) c->dns[1] = ip; }
                    while (*p && *p != ',') p++;
                }
            } else if (!strcmp(k, "MTU")) { long m = strnum(v); if (m >= 576 && m <= 1500) c->mtu = (int)m; }
        } else if (sect == 2) {
            if (!strcmp(k, "PublicKey")) { if (key(c->peer, v)) { *why = "PublicKey: not a key"; return -1; } }
            else if (!strcmp(k, "PresharedKey")) { if (key(c->psk, v)) { *why = "PresharedKey: not a key"; return -1; } }
            else if (!strcmp(k, "PersistentKeepalive")) { long s = strnum(v); c->keepalive = s > 0 && s < 65536 ? (int)s : 0; }
            else if (!strcmp(k, "Endpoint")) {
                char *colon = strrchr(v, ':');
                if (!colon || *v == '[') { *why = "Endpoint: HOST:PORT (IPv4)"; return -1; }
                *colon = 0;
                long port = strnum(colon + 1);
                if (port <= 0 || port > 65535) { *why = "Endpoint: no port"; return -1; }
                strlcpy(c->host[0], v, sizeof c->host[0]); c->port[0] = (uint16_t)port; c->nremote = 1;
            } else if (!strcmp(k, "AllowedIPs")) {
                for (char *p = v; *p;) {
                    while (*p == ' ' || *p == ',') p++;
                    uint32_t ip; int bits;
                    if (!vip(p, &ip, &bits) && c->nroutes < 16) {
                        c->route[c->nroutes][1] = mask_of(bits);
                        c->route[c->nroutes][0] = ip & mask_of(bits);
                        c->nroutes++;
                    }
                    while (*p && *p != ',') p++;
                }
            }
        }
    }
    static const uint8_t z[32];
    if (ct_equal(c->priv, z, 32)) { *why = "no PrivateKey"; return -1; }
    if (!peers || ct_equal(c->peer, z, 32)) { *why = "no [Peer] with a PublicKey"; return -1; }
    if (!c->nremote) { *why = "no Endpoint: the server's HOST:PORT"; return -1; }
    if (!haveaddr) { *why = "no IPv4 Address"; return -1; }
    if (!c->nroutes) { *why = "no IPv4 AllowedIPs"; return -1; }
    return 0;
}

static void into(const uint8_t *p, size_t n) { send_data(p, n); }
static void dgram(uint32_t ip, uint16_t port, const uint8_t *m, size_t n)
{
    if (ip != srv || port != srvport || !n) return;
    if (m[0] == 4 && n >= 32) data(m, n);
    else if (m[0] == 2) response(m, n);
    else if (m[0] == 3) cookie_reply(m, n);
}

long wg_run(conf_t *c)
{
    memcpy(spriv, c->priv, 32); memcpy(rpub, c->peer, 32); memcpy(psk, c->psk, 32);
    x25519_base(spub, spriv);
    x25519(ss, spriv, rpub);
    hash2(mac1_r, "mac1----", 8, rpub, 32);
    hash2(mac1_i, "mac1----", 8, spub, 32);
    hash2(cookie_key, "cookie--", 8, rpub, 32);
    memset(&cur, 0, sizeof cur); memset(&prev, 0, sizeof prev); memset(&hs, 0, sizeof hs);
    up = 0; nwaiting = 0; cookie_at = 0;
    long e = resolve(c, 0, &srv);
    if (e < 0) { state("error: %s: %s", c->host[0], net_strerror(e)); return e; }
    srvport = c->port[0];
    sock = net_udp(0);
    if (sock < 0) return sock;
    /* netd routes into the tunnel once it has the address: set at the first keys */
    tun.ip = 0; tun.mask = c->mask; tun.dns[0] = c->dns[0]; tun.dns[1] = c->dns[1];
    memset(tun.excl, 0, sizeof tun.excl); tun.excl[0] = srv;
    memcpy(tun.route, c->route, sizeof tun.route); tun.nroutes = c->nroutes;
    tun.mtu = c->mtu;
    char a[16];
    state("connecting to %s (%s:%u)", c->host[0], net_ntoa(srv, a), (unsigned)srvport);
    last_sent = last_recv = last_data_sent = last_data_recv = 0;
    initiate();
    static const tun_cb_t cb = { into, dgram };
    for (;;) {
        int ready;
        long n = tun_wait(sock, 250, &cb, &ready);
        if (n < 0) { e = n; break; }
        if (up == 1) {                             /* the first keys: route */
            up = 2;
            tun.ip = c->addr;
            state("connected");
        } else if (up && cur.live && !hs.on && strncmp(tun.state, "connected", 9) && ms_now() - cur.born < 1000)
            state("connected");
        timers();
        if (c->keepalive && cur.live && ms_now() - last_sent >= c->keepalive * 1000L) send_data(0, 0);
    }
    net_close(sock);
    wipe(spriv, 32); wipe(ss, 32); wipe(&cur, sizeof cur); wipe(&prev, sizeof prev);
    return e;
}
