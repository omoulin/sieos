/*
 * ovpn.c - An OpenVPN client (the protocol of OpenVPN 2.4 to 2.6), in tun
 * mode, over UDP or TCP:
 *
 *   control channel   reliable packets (acknowledged, sent again): a reset
 *                     each way, then a TLS session carried inside them, in
 *                     which both sides send random key material
 *                     ("key method 2"), and we ask for our settings
 *                     (PUSH_REQUEST -> PUSH_REPLY: address, routes, DNS,
 *                     the data cipher, the peer id)
 *   data channel      IP packets sealed with AES-GCM or ChaCha20-Poly1305
 *                     (P_DATA_V2: op and peer id, packet id, tag, data)
 *
 * The control packets may carry an HMAC (tls-auth) or be encrypted too
 * (tls-crypt), with a static key both sides have. The server's certificate
 * must chain to the file's CA (and, if the file says, be a server's and
 * bear a name); ours (an RSA or EC key) goes if the server asks; a user
 * and password if the file says auth-user-pass. The data keys come from the
 * key material by TLS 1.0's PRF, as OpenVPN does unless both ask for TLS's
 * exporter. The server may start new keys (a "soft reset", hourly): the
 * old ones go on while the new TLS session runs.
 *
 * Not done: TAP (ethernet) tunnels, tls-crypt-v2, static keys (no TLS),
 * CBC data ciphers, compression (only its framing: comp-lzo no, compress
 * stub), IPv6, HTTP or SOCKS proxies, encrypted private keys.
 *
 * Part of SIEOS. (c) Olivier Moulin. SPDX-License-Identifier: GPL-3.0-only
 */
#include "vpn.h"

enum { P_SOFT_RESET = 3, P_CONTROL = 4, P_ACK = 5, P_DATA_V1 = 6, P_HARD_RESET_C = 7, P_HARD_RESET_S = 8, P_DATA_V2 = 9 };
#define CHUNK    1100                          /* TLS bytes per control packet */
#define WINDOW   4                             /* control packets out, not yet acknowledged */
#define OUTQ     64
static const uint8_t PING[16] = { 0x2a, 0x18, 0x7b, 0xf3, 0x64, 0x1e, 0xb4, 0xcb, 0x07, 0xed, 0x2d, 0x0a, 0x98, 0x1f, 0xc7, 0x48 };

/* A key state: one TLS session (key id 0, then 1..7 at each soft reset)
 * and the reliability layer under it. */
typedef struct { uint32_t pid; uint8_t op; uint16_t len; int64_t at; int tries; uint8_t *data; } msgout_t;
typedef struct {
    int id, used, failed, closing;
    uint32_t next_pid, want_pid;                /* ours to send; the next to take */
    msgout_t out[OUTQ]; int nout;
    struct { uint32_t pid; uint16_t len; uint8_t *data; } ooo[8];
    uint32_t acks[8]; int nacks;
    uint8_t *rx; size_t rxlen, rxcap;           /* in order, for TLS */
    int reset_seen;                             /* the server's reset (or soft reset) came */
    tls_t *tls;
} ks_t;
static ks_t ks[2];                              /* the keys' sessions: [cur] in use, the other a soft reset's */
static int cur;

/* The data channel's keys: the current ones, and the last for a while. */
typedef struct {
    int on, id;
    aead_t enc, dec;
    uint8_t enc_iv[8], dec_iv[8];
    uint32_t pid, rmax; uint64_t rbits;
    int64_t until;                              /* (the old ones: kept until then) */
} dk_t;
static dk_t dk, olddk;

static conf_t *C;
static long sock;
static int tcp;
static uint32_t srv;
static uint16_t srvport;
static uint8_t sid[8], rsid[8];
static int have_rsid;
static uint32_t ta_pid;                         /* tls-auth / tls-crypt's packet ids, and their time */
static uint32_t ta_time;
static int peer_id = -1, framing;               /* framing: 0, 1 comp-lzo (0xfa), 2 compress stub (swap), 3 stub-v2 */
static int aead_alg;
static int ping_s = 10, restart_s = 120;
static int64_t last_rx, last_tx;
static int pending_soft = -1;                   /* a soft reset's key id, to start */
static uint8_t tcpin[1 << 17]; static size_t tcpinlen;
static uint8_t tcpout[1 << 16]; static size_t tcpoutlen;
static long transport_err;

/* ---- The static key's HMAC (tls-auth) or AES-256-CTR + HMAC-SHA256 (tls-crypt):
 * keys[0] and [1], each 64 bytes of cipher key then 64 of HMAC key. A
 * client sends with [1] and reads with [0] (tls-auth's key-direction 1;
 * without a direction, [0] both ways). */
static size_t ta_len(void) { return C->tamode == 2 ? 32 : C->taalg ? sha_len(C->taalg) : 20; }   /* (0: SHA-1) */
static void ta_hmac(uint8_t *out, const uint8_t *key, const uint8_t *m, size_t n)
{
    if (C->tamode == 2) hmac(SHA256, out, key, 32, m, n);
    else if (!C->taalg) hmac_sha1(out, key, 20, m, n);
    else hmac(C->taalg, out, key, ta_len(), m, n);
}
static const uint8_t *ta_key(int out, int part)          /* part 0 cipher, 1 hmac */
{
    int k = C->tamode == 2 || C->tadir == 1 ? out : C->tadir == 0 ? !out : 0;
    return C->ta + 128 * k + 64 * part;
}
static void ctr_xor(const uint8_t key[32], const uint8_t iv[16], uint8_t *p, size_t n)
{
    uint32_t rk[60];
    uint8_t c[16], ks_[16];
    aes_expand(rk, key, 8);
    memcpy(c, iv, 16);
    for (size_t i = 0; i < n; i += 16) {
        aes_encrypt(rk, 14, c, ks_);
        for (size_t j = 0; j < 16 && i + j < n; j++) p[i + j] ^= ks_[j];
        for (int b = 15; b >= 0 && !++c[b]; b--) ;
    }
    wipe(rk, sizeof rk); wipe(ks_, 16);
}

/* ---- Sending a packet to the server (TCP: a 16-bit length before it). */
static void xmit(const uint8_t *p, size_t n)
{
    if (tcp) {
        if (tcpoutlen + 2 + n > sizeof tcpout) return;
        tcpout[tcpoutlen] = (uint8_t)(n >> 8); tcpout[tcpoutlen + 1] = (uint8_t)n;
        memcpy(tcpout + tcpoutlen + 2, p, n);
        tcpoutlen += 2 + n;
    } else tun_sendto(sock, srv, srvport, p, n);
    last_tx = ms_now();
}

/* A control packet: op | key id, our session id, [tls-auth / tls-crypt],
 * the acknowledgements (then the server's session id), the message's id
 * (not for P_ACK), the payload. */
static void control_send(ks_t *k, int op, uint32_t pid, const uint8_t *data, size_t n)
{
    static uint8_t body[CHUNK + 128], pkt[CHUNK + 256];
    size_t b = 0;
    int na = k->nacks > 8 ? 8 : k->nacks;
    body[b++] = (uint8_t)na;
    for (int i = 0; i < na; i++) { pbe32(body + b, k->acks[i]); b += 4; }
    if (na) { memcpy(body + b, rsid, 8); b += 8; }
    memmove(k->acks, k->acks + na, (size_t)(k->nacks - na) * 4); k->nacks -= na;
    if (op != P_ACK) { pbe32(body + b, pid); b += 4; }
    memcpy(body + b, data, n); b += n;
    size_t o = 0;
    pkt[o++] = (uint8_t)(op << 3 | k->id);
    memcpy(pkt + o, sid, 8); o += 8;
    if (!C->tamode) { memcpy(pkt + o, body, b); o += b; }
    else {
        uint8_t pt[8];
        pbe32(pt, ++ta_pid); pbe32(pt + 4, ta_time);
        if (C->tamode == 1) {                    /* HMAC over pid, time, op, sid, the rest */
            static uint8_t m[CHUNK + 256];
            size_t hl = ta_len();
            memcpy(m, pt, 8); m[8] = pkt[0]; memcpy(m + 9, sid, 8); memcpy(m + 17, body, b);
            ta_hmac(pkt + o, ta_key(1, 1), m, 17 + b);
            o += hl;
            memcpy(pkt + o, pt, 8); o += 8;
            memcpy(pkt + o, body, b); o += b;
        } else {                                 /* tls-crypt: tag = HMAC(header, plaintext), CTR with it */
            static uint8_t m[CHUNK + 256];
            memcpy(pkt + o, pt, 8); o += 8;
            memcpy(m, pkt, 17); memcpy(m + 17, body, b);
            ta_hmac(pkt + o, ta_key(1, 1), m, 17 + b);
            memcpy(pkt + o + 32, body, b);
            ctr_xor(ta_key(1, 0), pkt + o, pkt + o + 32, b);
            o += 32 + b;
        }
    }
    xmit(pkt, o);
}

static void queue_msg(ks_t *k, int op, const uint8_t *data, size_t n)
{
    if (k->nout >= OUTQ) { k->failed = 1; return; }
    msgout_t *m = &k->out[k->nout++];
    m->pid = k->next_pid++; m->op = (uint8_t)op; m->len = (uint16_t)n; m->at = 0; m->tries = 0;
    m->data = malloc(n ? n : 1);
    if (!m->data) { k->failed = 1; k->nout--; return; }
    memcpy(m->data, data, n);
}

/* Send what is due: messages not yet sent within the window, those whose
 * time came (again), and the acknowledgements owed. */
static void control_due(ks_t *k)
{
    int64_t now = ms_now();
    for (int i = 0; i < k->nout && i < WINDOW; i++) {
        msgout_t *m = &k->out[i];
        if (m->at && now < m->at) continue;
        if (m->tries >= 12) { k->failed = 1; return; }
        control_send(k, m->op, m->pid, m->data, m->len);
        m->tries++;
        m->at = now + (1000L << (m->tries > 4 ? 4 : m->tries));
    }
    if (k->nacks) control_send(k, P_ACK, 0, 0, 0);
}

static void acked(ks_t *k, uint32_t pid)
{
    for (int i = 0; i < k->nout; i++)
        if (k->out[i].pid == pid) {
            free(k->out[i].data);
            memmove(k->out + i, k->out + i + 1, (size_t)(k->nout - i - 1) * sizeof *k->out);
            k->nout--;
            return;
        }
}

static void take(ks_t *k, const uint8_t *p, size_t n)
{
    if (k->rxlen + n > k->rxcap) {
        size_t cap = k->rxcap ? k->rxcap * 2 : 16384;
        while (cap < k->rxlen + n) cap *= 2;
        uint8_t *r = realloc(k->rx, cap);
        if (!r) { k->failed = 1; return; }
        k->rx = r; k->rxcap = cap;
    }
    memcpy(k->rx + k->rxlen, p, n);
    k->rxlen += n;
}

static void soft_reset_start(int id);
/* A control packet from the server (after tls-auth / tls-crypt). */
static void control_in(int op, int id, const uint8_t *rs, const uint8_t *p, size_t n)
{
    ks_t *k = 0;
    for (int i = 0; i < 2; i++) if (ks[i].used && ks[i].id == id) k = &ks[i];
    if (!k && op == P_SOFT_RESET && have_rsid && !memcmp(rs, rsid, 8)) {
        pending_soft = id;                      /* the server starts new keys */
        return;
    }
    if (!k) return;
    if (have_rsid ? memcmp(rs, rsid, 8) : op != P_HARD_RESET_S) return;
    if (n < 1) return;
    size_t na = p[0], i = 1;
    if (1 + 4 * na + (na ? 8 : 0) > n) return;
    for (size_t a = 0; a < na; a++, i += 4) acked(k, be32(p + i));
    if (na) { if (memcmp(p + i, sid, 8)) return; i += 8; }
    if (op == P_ACK) return;
    if (i + 4 > n) return;
    uint32_t pid = be32(p + i);
    i += 4;
    if (op == P_HARD_RESET_S && !have_rsid) { memcpy(rsid, rs, 8); have_rsid = 1; }
    if (k->nacks < 8) k->acks[k->nacks++] = pid;
    if (pid < k->want_pid) return;              /* again: acknowledged again */
    if (pid > k->want_pid) {                    /* early: kept */
        for (int j = 0; j < 8; j++)
            if (!k->ooo[j].data && pid - k->want_pid < 16) {
                k->ooo[j].data = malloc(n - i ? n - i : 1);
                if (!k->ooo[j].data) return;
                memcpy(k->ooo[j].data, p + i, n - i);
                k->ooo[j].len = (uint16_t)(n - i); k->ooo[j].pid = pid;
                return;
            }
        return;
    }
    if (op == P_HARD_RESET_S || op == P_SOFT_RESET) k->reset_seen = 1;
    else take(k, p + i, n - i);
    k->want_pid++;
    for (int again = 1; again;) {
        again = 0;
        for (int j = 0; j < 8; j++)
            if (k->ooo[j].data && k->ooo[j].pid == k->want_pid) {
                take(k, k->ooo[j].data, k->ooo[j].len);
                free(k->ooo[j].data); k->ooo[j].data = 0;
                k->want_pid++; again = 1;
            }
    }
}

/* ---- The data channel. */
static void data_send(const uint8_t *p, size_t n, int ping)
{
    static uint8_t pkt[1600], pl[1520];
    if (!dk.on || n + 1 > sizeof pl) return;
    size_t l = 0;
    if (framing == 1) pl[l++] = 0xfa;
    if (framing == 2 && n) { pl[l++] = 0xfb; memcpy(pl + l, p + 1, n - 1); pl[l + n - 1] = p[0]; l += n; }
    else if (framing == 3 && n && p[0] == 0x50) { pl[l++] = 0x50; pl[l++] = 0; memcpy(pl + l, p, n); l += n; }
    else { memcpy(pl + l, p, n); l += n; }
    (void)ping;
    size_t h = 0;
    uint8_t no[12];
    if (peer_id >= 0) { pbe32(pkt, (uint32_t)(P_DATA_V2 << 3 | dk.id) << 24 | (uint32_t)peer_id); h = 4; }
    else { pkt[0] = (uint8_t)(P_DATA_V1 << 3 | dk.id); h = 1; }
    pbe32(pkt + h, ++dk.pid);
    memcpy(no, pkt + h, 4); memcpy(no + 4, dk.enc_iv, 8);
    static uint8_t sealed[1600];
    aead_seal(&dk.enc, no, peer_id >= 0 ? pkt : pkt + h, peer_id >= 0 ? 8 : 4, pl, l, sealed);
    memcpy(pkt + h + 4, sealed + l, 16);        /* the tag, then the data */
    memcpy(pkt + h + 20, sealed, l);
    xmit(pkt, h + 20 + l);
}

static int data_replay(dk_t *k, uint32_t c, int mark)
{
    if (c > k->rmax) { if (mark) { uint32_t sh = c - k->rmax; k->rbits = sh >= 64 ? 1 : k->rbits << sh | 1; k->rmax = c; } return 1; }
    uint32_t d = k->rmax - c;
    if (d >= 64 || k->rbits >> d & 1) return 0;
    if (mark) k->rbits |= 1ULL << d;
    return 1;
}

static void data_in(const uint8_t *p, size_t n)
{
    static uint8_t pl[1600], sealed[1600];
    int v2 = p[0] >> 3 == P_DATA_V2, id = p[0] & 7;
    size_t h = v2 ? 4 : 1;
    if (n < h + 20 || n - h - 20 > sizeof pl) return;
    dk_t *k = dk.on && dk.id == id ? &dk : olddk.on && olddk.id == id && ms_now() < olddk.until ? &olddk : 0;
    if (!k) return;
    uint32_t pid = be32(p + h);
    if (!pid || !data_replay(k, pid, 0)) return;
    uint8_t no[12];
    memcpy(no, p + h, 4); memcpy(no + 4, k->dec_iv, 8);
    size_t l = n - h - 20;
    memcpy(sealed, p + h + 20, l); memcpy(sealed + l, p + h + 4, 16);
    if (aead_open(&k->dec, no, v2 ? p : p + h, v2 ? 8 : 4, sealed, l + 16, pl)) return;
    data_replay(k, pid, 1);
    last_rx = ms_now();
    uint8_t *q = pl;
    if (framing == 1) { if (!l || q[0] != 0xfa) return; q++; l--; }
    else if (framing == 2 && l) {
        if (q[0] != 0xfb) return;                /* (compressed: not done) */
        q[0] = q[l - 1]; l--;
    } else if (framing == 3 && l >= 2 && q[0] == 0x50) { if (q[1]) return; q += 2; l -= 2; }
    if (l == 16 && !memcmp(q, PING, 16)) return;
    if (l && (q[0] >> 4) == 4) tun_put(q, l);
}

/* ---- One turn of the loop: what came, what is due. */
static void packet_in(const uint8_t *p, size_t n)
{
    if (!n) return;
    int op = p[0] >> 3, id = p[0] & 7;
    if (op == P_DATA_V2 || op == P_DATA_V1) { data_in(p, n); return; }
    if (op != P_SOFT_RESET && op != P_CONTROL && op != P_ACK && op != P_HARD_RESET_S) return;
    if (n < 9) return;
    const uint8_t *rs = p + 1;
    static uint8_t body[2048];
    size_t b;
    if (!C->tamode) { b = n - 9; if (b > sizeof body) return; memcpy(body, p + 9, b); }
    else if (C->tamode == 1) {
        size_t hl = ta_len();
        if (n < 9 + hl + 8 || n - 9 - hl - 8 > sizeof body - 17) return;
        static uint8_t m[2100];
        uint8_t mac[64];
        memcpy(m, p + 9 + hl, 8); m[8] = p[0]; memcpy(m + 9, rs, 8);
        b = n - 9 - hl - 8;
        memcpy(m + 17, p + 17 + hl, b);
        ta_hmac(mac, ta_key(0, 1), m, 17 + b);
        if (!ct_equal(mac, p + 9, hl)) return;
        memcpy(body, p + 17 + hl, b);
    } else {
        if (n < 17 + 32 || n - 49 > sizeof body) return;
        static uint8_t m[2100];
        uint8_t tag[32];
        b = n - 49;
        memcpy(body, p + 49, b);
        ctr_xor(ta_key(0, 0), p + 17, body, b);
        memcpy(m, p, 17); memcpy(m + 17, body, b);
        ta_hmac(tag, ta_key(0, 1), m, 17 + b);
        if (!ct_equal(tag, p + 17, 32)) return;
    }
    last_rx = ms_now();
    control_in(op, id, rs, body, b);
}
static void pk_into(const uint8_t *p, size_t n) { data_send(p, n, 0); }
static void pk_dgram(uint32_t ip, uint16_t port, const uint8_t *d, size_t n) { if (ip == srv && port == srvport) packet_in(d, n); }

static long pump(unsigned ms)
{
    static const tun_cb_t cb = { pk_into, pk_dgram };
    for (int i = 0; i < 2; i++) if (ks[i].used) control_due(&ks[i]);
    if (tcp && tcpoutlen) {
        long e = net_send(sock, tcpout, tcpoutlen);
        tcpoutlen = 0;
        if (e < 0) return transport_err = e;
    }
    int ready;
    long r = tun_wait(sock, ms, &cb, &ready);
    if (r < 0) return r;
    if (tcp && ready & (NET_IN | NET_ERR)) {
        long g = net_recv(sock, tcpin + tcpinlen, sizeof tcpin - tcpinlen, 1);
        if (g == 0) return transport_err = -ECONNRESET;
        if (g > 0) tcpinlen += (size_t)g;
        size_t off = 0;
        while (off + 2 <= tcpinlen) {
            size_t l = (size_t)tcpin[off] << 8 | tcpin[off + 1];
            if (off + 2 + l > tcpinlen) break;
            packet_in(tcpin + off + 2, l);
            off += 2 + l;
        }
        memmove(tcpin, tcpin + off, tcpinlen - off);
        tcpinlen -= off;
    }
    for (int i = 0; i < 2; i++) if (ks[i].used) control_due(&ks[i]);
    if (dk.on && ping_s && ms_now() - last_tx >= ping_s * 1000L) data_send(PING, 16, 1);
    if (tcp && tcpoutlen) {
        long e = net_send(sock, tcpout, tcpoutlen);
        tcpoutlen = 0;
        if (e < 0) return transport_err = e;
    }
    return 0;
}

/* TLS's records go through the key state's reliable control messages. */
static long tls_io(void *ctx, int write, void *buf, size_t n, unsigned timeout)
{
    ks_t *k = ctx;
    if (write && k->closing) return (long)n;
    if (write) {
        for (size_t off = 0; off < n; off += CHUNK)
            queue_msg(k, P_CONTROL, (const uint8_t *)buf + off, n - off < CHUNK ? n - off : CHUNK);
        long e = pump(0);
        return e < 0 ? e : (long)n;
    }
    int64_t end = ms_now() + (timeout ? timeout : 20000);
    while (!k->rxlen) {
        if (k->failed) return -ECONNRESET;
        int64_t left = end - ms_now();
        if (left <= 0) return -ETIMEDOUT;
        long e = pump(left > 250 ? 250 : (unsigned)left);
        if (e < 0) return e;
    }
    size_t c = k->rxlen < n ? k->rxlen : n;
    memcpy(buf, k->rx, c);
    memmove(k->rx, k->rx + c, k->rxlen - c);
    k->rxlen -= c;
    return (long)c;
}

static void ks_free(ks_t *k)
{
    k->closing = 1;                             /* (no close_notify: for a server, a control packet */
    if (k->tls) tls_close(k->tls);              /* under a key it has replaced is an error) */
    for (int i = 0; i < k->nout; i++) free(k->out[i].data);
    for (int i = 0; i < 8; i++) free(k->ooo[i].data);
    free(k->rx);
    memset(k, 0, sizeof *k);
}

/* ---- Our key and certificate (PEM in the file, DER here). */
static int der(const uint8_t **p, const uint8_t *end, int tag, const uint8_t **v, size_t *len)
{
    const uint8_t *q = *p;
    if (q + 2 > end || (tag >= 0 && *q != tag)) return -1;
    size_t l = q[1];
    q += 2;
    if (l & 0x80) {
        int k = l & 0x7f;
        if (k < 1 || k > 3 || q + k > end) return -1;
        l = 0;
        while (k--) l = l << 8 | *q++;
    }
    if (q + l > end) return -1;
    *v = q; *len = l; *p = q + l;
    return 0;
}
static struct { int type; const uint8_t *n, *d; size_t nlen, dlen; uint8_t ec[48]; } K;
static const uint8_t OID_RSA[] = { 0x2a, 0x86, 0x48, 0x86, 0xf7, 0x0d, 0x01, 0x01, 0x01 };
static const uint8_t OID_P256[] = { 0x2a, 0x86, 0x48, 0xce, 0x3d, 0x03, 0x01, 0x07 };
static const uint8_t OID_P384[] = { 0x2b, 0x81, 0x04, 0x00, 0x22 };
static int ec_key(const uint8_t *p, const uint8_t *end, int curve)   /* ECPrivateKey (SEC 1) */
{
    const uint8_t *s, *v, *q; size_t sl, vl;
    if (der(&p, end, 0x30, &s, &sl)) return -1;
    q = s;
    if (der(&q, s + sl, 0x02, &v, &vl) || der(&q, s + sl, 0x04, &v, &vl)) return -1;
    const uint8_t *priv = v; size_t pl = vl;
    if (!curve && !der(&q, s + sl, 0xa0, &v, &vl)) {
        const uint8_t *o, *r = v; size_t ol;
        if (der(&r, v + vl, 0x06, &o, &ol)) return -1;
        curve = ol == sizeof OID_P256 && !memcmp(o, OID_P256, ol) ? X509_P256 : ol == sizeof OID_P384 && !memcmp(o, OID_P384, ol) ? X509_P384 : 0;
    }
    if (!curve) return -1;
    size_t L = curve == X509_P256 ? 32 : 48;
    if (pl > L) return -1;
    memset(K.ec, 0, sizeof K.ec);
    memcpy(K.ec + L - pl, priv, pl);
    K.type = curve;
    return 0;
}
static int rsa_key(const uint8_t *p, const uint8_t *end)             /* RSAPrivateKey (PKCS #1) */
{
    const uint8_t *s, *v, *q; size_t sl, vl;
    if (der(&p, end, 0x30, &s, &sl)) return -1;
    q = s;
    if (der(&q, s + sl, 0x02, &v, &vl)) return -1;
    if (der(&q, s + sl, 0x02, &K.n, &K.nlen) || der(&q, s + sl, 0x02, &v, &vl) || der(&q, s + sl, 0x02, &K.d, &K.dlen)) return -1;
    K.type = X509_RSA;
    return 0;
}
static int load_key(const uint8_t *k, size_t n)
{
    const uint8_t *p = k, *end = k + n, *s, *v, *q; size_t sl, vl;
    if (der(&p, end, 0x30, &s, &sl)) return -1;
    q = s;
    if (der(&q, s + sl, 0x02, &v, &vl)) return -1;
    if (q < s + sl && *q == 0x30) {                                   /* PKCS #8 */
        const uint8_t *a, *o, *r; size_t al, ol;
        if (der(&q, s + sl, 0x30, &a, &al)) return -1;
        r = a;
        if (der(&r, a + al, 0x06, &o, &ol)) return -1;
        int curve = 0;
        if (ol != sizeof OID_RSA || memcmp(o, OID_RSA, ol)) {
            const uint8_t *c; size_t cl;
            if (der(&r, a + al, 0x06, &c, &cl)) return -1;
            curve = cl == sizeof OID_P256 && !memcmp(c, OID_P256, cl) ? X509_P256 : cl == sizeof OID_P384 && !memcmp(c, OID_P384, cl) ? X509_P384 : -1;
            if (curve < 0) return -1;
        }
        if (der(&q, s + sl, 0x04, &v, &vl)) return -1;
        return curve ? ec_key(v, v + vl, curve) : rsa_key(v, v + vl);
    }
    if (q < s + sl && *q == 0x02) return rsa_key(k, end);              /* PKCS #1 */
    return ec_key(k, end, 0);                                          /* SEC 1 */
}
static size_t der_int(uint8_t *o, const uint8_t *v, size_t L)
{
    while (L > 1 && !*v) { v++; L--; }
    size_t pad = *v & 0x80 ? 1 : 0;
    o[0] = 2; o[1] = (uint8_t)(L + pad);
    if (pad) o[2] = 0;
    memcpy(o + 2 + pad, v, L);
    return 2 + pad + L;
}
static long sign(void *ctx, unsigned scheme, const uint8_t *hash, size_t hlen, uint8_t *sig)
{
    (void)ctx;
    if (K.type == X509_RSA) {
        int alg = (scheme & 0xff) == 1 ? (int)(scheme >> 8) - 3 : (int)scheme - 0x0803;   /* 0401, 0804 -> SHA256 */
        uint8_t salt[64];
        sys_random(salt, sizeof salt);
        if (rsa_sign(K.n, K.nlen, K.d, K.dlen, alg, hash, (scheme >> 8) == 8, salt, sig)) return -1;
        size_t nl = K.nlen;
        for (const uint8_t *q = K.n; nl && !*q; q++) nl--;
        return (long)nl;
    }
    int L = K.type == X509_P256 ? 32 : 48;
    uint8_t r[48], s[48], k[48];
    for (int t = 0; t < 4; t++) {
        sys_random(k, L);
        if (!ecdsa_sign(K.type == X509_P256 ? P256 : P384, K.ec, k, hash, hlen, r, s)) {
            size_t a = der_int(sig + 2, r, L);
            a += der_int(sig + 2 + a, s, L);
            sig[0] = 0x30; sig[1] = (uint8_t)a;
            wipe(k, sizeof k);
            return (long)(2 + a);
        }
    }
    return -1;
}

/* ---- TLS 1.0's PRF: P_MD5 over one half of the secret, xor P_SHA1 over the other. */
static void p_hash(int sha, uint8_t *out, size_t n, const uint8_t *sec, size_t sl, const uint8_t *seed, size_t seedl)
{
    uint8_t a[20], t[20], buf[20 + 160];
    size_t hl = sha ? 20 : 16;
    memcpy(buf, seed, seedl);
    if (sha) hmac_sha1(a, sec, sl, seed, seedl); else hmac_md5(a, sec, sl, seed, seedl);
    for (size_t o = 0; o < n; o += hl) {
        memcpy(buf, a, hl); memcpy(buf + hl, seed, seedl);
        if (sha) hmac_sha1(t, sec, sl, buf, hl + seedl); else hmac_md5(t, sec, sl, buf, hl + seedl);
        for (size_t i = 0; i < hl && o + i < n; i++) out[o + i] ^= t[i];
        if (sha) hmac_sha1(a, sec, sl, a, hl); else hmac_md5(a, sec, sl, a, hl);
    }
}
static void prf(uint8_t *out, size_t n, const uint8_t *sec, size_t sl, const char *label, const uint8_t *s1, size_t l1, const uint8_t *s2, size_t l2)
{
    uint8_t seed[160];
    size_t ll = strlen(label), half = (sl + 1) / 2;
    memcpy(seed, label, ll); memcpy(seed + ll, s1, l1); memcpy(seed + ll + l1, s2, l2);
    memset(out, 0, n);
    p_hash(0, out, n, sec, half, seed, ll + l1 + l2);
    p_hash(1, out, n, sec + sl - half, half, seed, ll + l1 + l2);
}

/* ---- One key state's TLS session, key method 2, and its data keys. */
static int ciph_alg(const char *c)
{
    return !strcmp(c, "AES-256-GCM") ? AEAD_AES256_GCM : !strcmp(c, "AES-128-GCM") ? AEAD_AES128_GCM
         : !strcmp(c, "CHACHA20-POLY1305") ? AEAD_CHACHA20_POLY1305 : 0;
}
static uint8_t keymat[256];                     /* the last key material, for the data keys */
static void put_str(uint8_t *b, size_t *o, const char *s)
{
    size_t l = strlen(s) + 1;
    b[*o] = (uint8_t)(l >> 8); b[*o + 1] = (uint8_t)l;
    memcpy(b + *o + 2, s, l);
    *o += 2 + l;
}
static void data_keys(int id)
{
    olddk = dk;
    olddk.until = ms_now() + 60000;
    memset(&dk, 0, sizeof dk);
    size_t kl = aead_alg == AEAD_AES128_GCM ? 16 : 32;
    (void)kl;
    aead_init(&dk.enc, aead_alg, keymat);               /* keys[0]: ours; keys[1]: the server's */
    memcpy(dk.enc_iv, keymat + 64, 8);
    aead_init(&dk.dec, aead_alg, keymat + 128);
    memcpy(dk.dec_iv, keymat + 192, 8);
    dk.id = id; dk.on = 1;
}

static long session(ks_t *k, const char **why)
{
    *why = 0;
    tls_cfg_t cfg = { .io = tls_io, .ctx = k, .flags = TLS_CHAIN };
    const uint8_t *certs[8]; size_t lens[8]; int nc = 0;
    if (C->cert && K.type) {
        const uint8_t *p = C->cert, *end = C->cert + C->certlen;
        while (p < end && nc < 8) {
            const uint8_t *s = p, *v; size_t l;
            if (der(&p, end, 0x30, &v, &l)) break;
            certs[nc] = s; lens[nc++] = (size_t)(p - s);
        }
        cfg.certs = certs; cfg.lens = lens; cfg.ncerts = nc; cfg.keytype = K.type; cfg.sign = sign;
    }
    long e;
    tls_t *t = tls_start(&cfg, &e);
    if (!t) { *why = e == -EIO ? "TLS: the server's signature does not fit its certificate" : 0; return e; }
    k->tls = t;
    /* the server's certificate: from the file's CA; a server's; its name */
    const uint8_t **sc; const size_t *sl;
    int n = tls_certs(t, &sc, &sl);
    net_info_t ni;
    const char *w = 0;
    if (net_info(&ni) < 0) ni.time = 0;
    if (x509_verify_roots(sc, sl, n, 0, ni.time, C->ca, C->calen, &w)) {
        static char m[96];
        strlcpy(m, "the server's certificate: ", sizeof m);
        strlcpy(m + strlen(m), w, sizeof m - strlen(m));
        *why = m;
        return VPN_FATAL;
    }
    x509_t leaf;
    if (x509_parse(&leaf, sc[0], sl[0])) { *why = "the server's certificate: unreadable"; return VPN_FATAL; }
    static const uint8_t SERVER_AUTH[] = { 0x06, 0x08, 0x2b, 0x06, 0x01, 0x05, 0x05, 0x07, 0x03, 0x01 };
    if (C->redirect & 2) {                     /* (remote-cert-tls server) */
        int ok = 0;
        for (size_t i = 0; i + sizeof SERVER_AUTH <= sl[0]; i++) if (!memcmp(sc[0] + i, SERVER_AUTH, sizeof SERVER_AUTH)) ok = 1;
        if (!ok) { *why = "the server's certificate is not a server's (remote-cert-tls)"; return VPN_FATAL; }
    }
    if (C->x509name[0]) {                     /* (verify-x509-name: its CN, in the subject's DER) */
        size_t nl = strlen(C->x509name), cl = 0;
        const uint8_t *cn = 0;
        for (size_t i = 0; i + 7 <= leaf.slen; i++)
            if (!memcmp(leaf.subject + i, "\x06\x03\x55\x04\x03", 5) && i + 7 + leaf.subject[i + 6] <= leaf.slen) {
                cn = leaf.subject + i + 7; cl = leaf.subject[i + 6];
            }
        int ok = cn && (C->x509type == 2 ? cl >= nl && !memcmp(cn, C->x509name, nl)
                                         : cl == nl && !memcmp(cn, C->x509name, nl));
        if (!ok) { *why = "the server's certificate bears another name (verify-x509-name)"; return VPN_FATAL; }
    }
    /* key method 2: our random material, options, user and password, what we are */
    static uint8_t m[2048];
    uint8_t pre[48], r1[32], r2[32];
    sys_random(pre, 48); sys_random(r1, 32); sys_random(r2, 32);
    size_t o = 0;
    memset(m, 0, 5); m[4] = 2; o = 5;
    memcpy(m + o, pre, 48); memcpy(m + o + 48, r1, 32); memcpy(m + o + 80, r2, 32); o += 112;
    put_str(m, &o, tcp ? "V4,dev-type tun,link-mtu 1551,tun-mtu 1500,proto TCPv4_CLIENT,keysize 256,key-method 2,tls-client"
                       : "V4,dev-type tun,link-mtu 1549,tun-mtu 1500,proto UDPv4,keysize 256,key-method 2,tls-client");
    if (C->auth_user) { put_str(m, &o, C->user); put_str(m, &o, C->pass); }
    else { m[o] = m[o + 1] = m[o + 2] = m[o + 3] = 0; o += 4; }
    put_str(m, &o, "IV_VER=2.6.14\nIV_PLAT=sieos\nIV_PROTO=2\nIV_NCP=2\nIV_CIPHERS=AES-256-GCM:AES-128-GCM:CHACHA20-POLY1305\nIV_MTU=1500\n");
    e = tls_write(t, m, o);
    wipe(m, o);
    if (e < 0) return e;
    /* the server's: 0, 2, its two randoms, its options */
    size_t have = 0;
    while (have < 71 || have < 71 + ((size_t)m[69] << 8 | m[70])) {
        long r = tls_read(t, m + have, sizeof m - have, 30000);
        if (r <= 0) { *why = "the server ended the session (TLS)"; return r < 0 ? r : -ECONNRESET; }
        have += (size_t)r;
        if (have >= sizeof m) return -EPROTO;
    }
    if (m[4] != 2) return -EPROTO;
    uint8_t master[48];
    prf(master, 48, pre, 48, "OpenVPN master secret", r1, 32, m + 5, 32);
    uint8_t seed[80];
    memcpy(seed, r2, 32); memcpy(seed + 32, m + 37, 32);
    uint8_t sids[16];
    memcpy(sids, sid, 8); memcpy(sids + 8, rsid, 8);
    prf(keymat, 256, master, 48, "OpenVPN key expansion", seed, 64, sids, 16);
    wipe(pre, 48); wipe(master, 48);
    return 0;
}

static void soft_reset_start(int id)
{
    ks_t *k = &ks[!cur];
    if (k->used) ks_free(k);
    k->used = 1; k->id = id;
    queue_msg(k, P_SOFT_RESET, 0, 0);
}

/* ---- The settings the server pushes (or the file gives). */
static void option(const char *o, int pushed)
{
    char w[6][64];
    int n = 0;
    for (const char *p = o; *p && n < 6;) {
        while (*p == ' ' || *p == '\t') p++;
        if (!*p) break;
        size_t l = 0;
        while (p[l] && p[l] != ' ' && p[l] != '\t') l++;
        if (l > 63) l = 63;
        memcpy(w[n], p, l); w[n][l] = 0;
        n++; p += l;
    }
    if (!n) return;
    uint32_t a, b;
    if (!strcmp(w[0], "ifconfig") && n >= 3 && !vip(w[1], &a, 0) && !vip(w[2], &b, 0)) {
        tun.ip = a;
        tun.mask = (b >> 24) == 255 ? b : 0xfffffffc;     /* subnet: a mask; net30: the peer's address */
    } else if (!strcmp(w[0], "route") && n >= 2 && !vip(w[1], &a, 0) && tun.nroutes < 16) {
        b = n >= 3 && !vip(w[2], &b, 0) ? b : 0xffffffff;
        tun.route[tun.nroutes][0] = a & b; tun.route[tun.nroutes++][1] = b;
    } else if (!strcmp(w[0], "redirect-gateway") && tun.nroutes < 16) {
        tun.route[tun.nroutes][0] = tun.route[tun.nroutes][1] = 0; tun.nroutes++;
    } else if (!strcmp(w[0], "dhcp-option") && n >= 3 && !strcmp(w[1], "DNS") && !vip(w[2], &a, 0)) {
        if (!tun.dns[0]) tun.dns[0] = a; else if (!tun.dns[1]) tun.dns[1] = a;
    } else if (!strcmp(w[0], "peer-id") && n >= 2) peer_id = (int)strnum(w[1]);
    else if (!strcmp(w[0], "cipher") && n >= 2 && ciph_alg(w[1])) aead_alg = ciph_alg(w[1]);
    else if (!strcmp(w[0], "ping") && n >= 2) ping_s = (int)strnum(w[1]);
    else if (!strcmp(w[0], "ping-restart") && n >= 2) restart_s = (int)strnum(w[1]);
    else if (!strcmp(w[0], "comp-lzo")) framing = 1;
    else if (!strcmp(w[0], "compress")) framing = n >= 2 && !strcmp(w[1], "stub-v2") ? 3 : n >= 2 && strcmp(w[1], "stub") ? -1 : 2;
    (void)pushed;
}

static long push(ks_t *k, const char **why)
{
    static char m[8192];
    size_t have = 0;
    int64_t asked = 0;
    for (int64_t end = ms_now() + 60000; ms_now() < end;) {
        if (ms_now() - asked >= 2000) {          /* asked (again, every 2 s) */
            long e = tls_write(k->tls, "PUSH_REQUEST", 13);
            if (e < 0) return e;
            asked = ms_now();
        }
        while (!k->rxlen && !tls_pending(k->tls) && ms_now() - asked < 2000) {
            long e = pump(250);
            if (e < 0) return e;
            if (k->failed) return -ECONNRESET;
        }
        if (!k->rxlen && !tls_pending(k->tls)) continue;
        long r = tls_read(k->tls, m + have, sizeof m - 1 - have, 10000);
        if (r <= 0) { *why = "the server ended the session"; return r < 0 ? r : -ECONNRESET; }
        have += (size_t)r;
        m[have] = 0;
        char *z;
        while ((z = memchr(m, 0, have))) {       /* whole messages, each ending with a 0 */
            if (!strncmp(m, "AUTH_FAILED", 11)) {
                static char w[96];
                strlcpy(w, m[11] == ',' && m[12] ? m + 12 : "the server refused the user name or password", sizeof w);
                *why = w;
                return VPN_FATAL;
            }
            if (!strncmp(m, "PUSH_REPLY", 10)) {
                int more = 0;
                for (char *p = m + 10; p && *p;) {
                    if (*p == ',') p++;
                    char *c = strchr(p, ',');
                    if (c) *c = 0;
                    if (!strcmp(p, "push-continuation 2")) more = 1;
                    option(p, 1);
                    p = c ? c + 1 : 0;
                }
                size_t l = (size_t)(z - m) + 1;
                memmove(m, m + l, have - l); have -= l;
                if (!more) return 0;
                continue;
            }
            size_t l = (size_t)(z - m) + 1;           /* (others: INFO, RESTART...) */
            memmove(m, m + l, have - l); have -= l;
        }
    }
    *why = "the server sent no settings";
    return -ETIMEDOUT;
}

/* ---- A connection to one server. */
static long connect_to(int i, const char **why)
{
    long e = resolve(C, i, &srv);
    if (e < 0) { static char w[160]; strlcpy(w, C->host[i], 128); strlcpy(w + strlen(w), ": cannot find it", 32); *why = w; return e; }
    srvport = C->port[i]; tcp = C->tcp[i];
    tun.ip = 0;
    memset(tun.excl, 0, sizeof tun.excl); tun.excl[0] = srv;
    tun.nroutes = 0; tun.dns[0] = tun.dns[1] = 0;
    memcpy(tun.route, C->route, sizeof tun.route); tun.nroutes = C->nroutes;
    char a[16];
    state("connecting to %s (%s:%u %s)", C->host[i], net_ntoa(srv, a), (unsigned)srvport, tcp ? "TCP" : "UDP");
    sock = tcp ? net_connect(srv, srvport, 10000) : net_udp(0);
    if (sock < 0) { *why = "cannot reach the server"; return sock; }
    tcpinlen = tcpoutlen = 0; transport_err = 0;
    memset(ks, 0, sizeof ks); memset(&dk, 0, sizeof dk); memset(&olddk, 0, sizeof olddk);
    cur = 0;
    sys_random(sid, 8); have_rsid = 0; ta_pid = 0; ta_time = (uint32_t)(sys_time(0) / 1000000000);
    peer_id = -1; framing = 0; aead_alg = 0; ping_s = 10; restart_s = 120; pending_soft = -1;
    last_rx = last_tx = ms_now();
    ks_t *k = &ks[0];
    k->used = 1; k->id = 0;
    queue_msg(k, P_HARD_RESET_C, 0, 0);
    for (int64_t end = ms_now() + 30000; !k->reset_seen;) {
        if (ms_now() > end || k->failed) { *why = "no answer from the server"; return -ETIMEDOUT; }
        if ((e = pump(250)) < 0) return e;
    }
    say("the server answered; TLS");
    if ((e = session(k, why)) < 0) return e;
    say("TLS: %s; asking for settings", tls_cipher(k->tls));
    if ((e = push(k, why)) < 0) return e;
    if (!aead_alg) { *why = "the server's data cipher: none of AES-GCM, ChaCha20-Poly1305"; return VPN_FATAL; }
    if (!tun.ip) { *why = "the server gave no address (ifconfig)"; return VPN_FATAL; }
    if (framing < 0) { *why = "the server compresses: not supported"; return VPN_FATAL; }
    data_keys(0);
    tun.mtu = tcp ? 1400 : 1400;
    state("connected");
    return 0;
}

/* After connecting: the data, pings, the server's new keys. */
static long serve(const char **why)
{
    for (;;) {
        long e = pump(500);
        if (e < 0) return e;
        int64_t now = ms_now();
        if (restart_s && now - last_rx > restart_s * 1000L) { *why = "the server went quiet"; return -ETIMEDOUT; }
        if (ks[cur].failed) { *why = "the server stopped answering"; return -ECONNRESET; }
        if (pending_soft >= 0 && !ks[!cur].used) {     /* new keys: a TLS session beside */
            int id = pending_soft;
            pending_soft = -1;
            soft_reset_start(id);
            ks_t *k = &ks[!cur];
            for (int64_t end = now + 30000; !k->reset_seen;) {
                if (ms_now() > end || k->failed) { *why = "new keys: no answer"; return -ETIMEDOUT; }
                if ((e = pump(250)) < 0) return e;
            }
            const char *w = 0;
            if ((e = session(k, &w)) < 0) { if (w) *why = w; return e; }
            data_keys(id);
            ks_free(&ks[cur]);
            cur = !cur;
            say("new keys (%d)", id);
        }
        ks_t *k = &ks[cur];
        if (k->tls && (k->rxlen || tls_pending(k->tls))) {   /* a message: RESTART, HALT... */
            char m[256];
            long r = tls_read(k->tls, m, sizeof m - 1, 1000);
            if (r <= 0) { *why = "the server ended the session"; return -ECONNRESET; }
            m[r] = 0;
            if (!strncmp(m, "RESTART", 7) || !strncmp(m, "HALT", 4)) { *why = "the server asked to reconnect"; return -ECONNRESET; }
        }
    }
}

long ovpn_run(conf_t *c)
{
    C = c;
    memset(&K, 0, sizeof K);
    if (c->key && load_key(c->key, c->keylen)) { state("error: our private key: unreadable (encrypted?)"); return VPN_FATAL; }
    long e = -ETIMEDOUT;
    for (int i = 0; i < c->nremote; i++) {
        const char *why = 0;
        e = connect_to(i, &why);
        if (!e) e = serve(&why);
        if (e == -ESHUTDOWN) break;
        if (sock > 0) { if (tcp) net_close(sock); else { tun_flush(); net_close(sock); } }
        sock = 0;
        ks_free(&ks[0]); ks_free(&ks[1]);
        memset(&dk, 0, sizeof dk); memset(&olddk, 0, sizeof olddk);
        tun.ip = 0;
        if (e == VPN_FATAL) { state("error: %s", why ? why : "refused"); break; }
        state("error: %s", why ? why : net_strerror(e));
    }
    if (sock > 0) net_close(sock);
    sock = 0;
    ks_free(&ks[0]); ks_free(&ks[1]);
    wipe(keymat, sizeof keymat); wipe(&K, sizeof K);
    return e;
}

/* ---- The file. Lines "option arguments", and <ca>...</ca> blocks. */
static int pem(uint8_t **out, size_t *olen, const char *text, const char *kind)
{
    /* every "-----BEGIN kind-----" block (kind 0: any), DER one after another */
    size_t cap = strlen(text), n = 0;
    uint8_t *o = malloc(cap + 1);
    if (!o) return -1;
    for (const char *p = text; (p = strstr(p, "-----BEGIN "));) {
        const char *e = strstr(p + 11, "-----");
        if (!e) break;
        int want = !kind || ((size_t)(e - p - 11) == strlen(kind) && !strncmp(p + 11, kind, strlen(kind)));
        const char *b = e + 5, *end = strstr(b, "-----END ");
        if (!end) break;
        if (want) {
            int r = b64(o + n, cap - n, b, (size_t)(end - b));
            if (r < 0) { free(o); return -1; }
            n += (size_t)r;
        }
        p = end + 9;
    }
    if (!n) { free(o); return -1; }
    *out = o; *olen = n;
    return 0;
}
static int hexkey(uint8_t k[256], const char *text)
{
    const char *p = strstr(text, "-----BEGIN OpenVPN Static key V1-----");
    if (!p) return -1;
    p += 37;
    int n = 0, hi = -1;
    for (; *p && n < 256; p++) {
        if (*p == '-') break;
        int v = *p >= '0' && *p <= '9' ? *p - '0' : *p >= 'a' && *p <= 'f' ? *p - 'a' + 10 : *p >= 'A' && *p <= 'F' ? *p - 'A' + 10 : -1;
        if (v < 0) continue;
        if (hi < 0) hi = v; else { k[n++] = (uint8_t)(hi << 4 | v); hi = -1; }
    }
    return n == 256 ? 0 : -1;
}

/* The blocks the file names as files: put in it (at import). */
static const char *BLOCKS[] = { "ca", "cert", "key", "tls-auth", "tls-crypt", "auth-user-pass", 0 };
int ovpn_import(char **text, const char *dir, const char **why)
{
    size_t cap = strlen(*text) + 1, len = 0;
    char *o = malloc(cap);
    if (!o) { *why = "no memory"; return -1; }
    for (char *line = *text, *next; line && *line; line = next) {
        next = strchr(line, '\n');
        size_t ll = next ? (size_t)(next - line) + 1 : strlen(line);
        if (next) next++;
        char w[32], arg[FS_PATH];
        int wl = 0;
        const char *p = line;
        while (*p == ' ' || *p == '\t') p++;
        while (p[wl] && p[wl] != ' ' && p[wl] != '\t' && p[wl] != '\n' && p[wl] != '\r' && wl < 31) { w[wl] = p[wl]; wl++; }
        w[wl] = 0;
        p += wl;
        while (*p == ' ' || *p == '\t') p++;
        size_t al = 0;
        while (p[al] && p[al] != ' ' && p[al] != '\t' && p[al] != '\n' && p[al] != '\r' && al < sizeof arg - 1) { arg[al] = p[al]; al++; }
        arg[al] = 0;
        int blk = -1;
        for (int i = 0; BLOCKS[i]; i++) if (!strcmp(w, BLOCKS[i])) blk = i;
        if (blk >= 0 && al && strcmp(arg, "[inline]") && !(blk == 5 && !strcmp(arg, "stdin"))) {
            char path[FS_PATH * 2];
            if (arg[0] == '/') strlcpy(path, arg, sizeof path);
            else { strlcpy(path, dir, sizeof path); strlcpy(path + strlen(path), "/", 2); strlcpy(path + strlen(path), arg, sizeof path - strlen(path)); }
            char *f = file_get(path, 0);
            if (!f) { static char m[FS_PATH + 32]; strlcpy(m, arg, FS_PATH); strlcpy(m + strlen(m), ": cannot read it", 20); *why = m; free(o); return -1; }
            size_t need = len + strlen(f) + 2 * strlen(w) + 64 + (strlen(p) - al);
            if (need + ll > cap) { cap = (need + ll) * 2; char *r = realloc(o, cap); if (!r) { free(f); free(o); return -1; } o = r; }
            /* the rest of the line (a key direction) stays, as key-direction */
            const char *rest = p + al;
            while (*rest == ' ' || *rest == '\t') rest++;
            if (blk == 3 && (*rest == '0' || *rest == '1')) { len += (size_t)(strlcpy(o + len, "key-direction ", 15)); o[len++] = *rest; o[len++] = '\n'; }
            o[len++] = '<'; len += strlcpy(o + len, w, cap - len); o[len++] = '>'; o[len++] = '\n';
            len += strlcpy(o + len, f, cap - len);
            if (len && o[len - 1] != '\n') o[len++] = '\n';
            o[len++] = '<'; o[len++] = '/'; len += strlcpy(o + len, w, cap - len); o[len++] = '>'; o[len++] = '\n';
            wipe(f, strlen(f)); free(f);
            continue;
        }
        if (len + ll + 1 > cap) { cap = (len + ll + 1) * 2; char *r = realloc(o, cap); if (!r) { free(o); return -1; } o = r; }
        memcpy(o + len, line, ll); len += ll;
    }
    o[len] = 0;
    wipe(*text, strlen(*text)); free(*text);
    *text = o;
    return 0;
}

int ovpn_parse(conf_t *c, char *text, const char **why)
{
    int proto_tcp = 0, defport = 1194, client = 0;
    char *ca = 0, *cert = 0, *key = 0, *ta = 0, *aup = 0;
    c->kind = NET_TUN_OVPN;
    c->mtu = 1400;
    c->tadir = -1;
    c->taalg = 0;
    *why = 0;
    for (char *line = text, *next; line && *line; line = next) {
        next = strchr(line, '\n');
        if (next) *next++ = 0;
        while (*line == ' ' || *line == '\t') line++;
        size_t l = strlen(line);
        while (l && (line[l - 1] == '\r' || line[l - 1] == ' ' || line[l - 1] == '\t')) line[--l] = 0;
        if (!*line || *line == '#' || *line == ';') continue;
        if (*line == '<' && line[1] != '/') {            /* an inline block */
            char tag[40], close[44];
            size_t tl = 0;
            while (line[1 + tl] && line[1 + tl] != '>') tl++;
            if (tl >= sizeof tag) tl = sizeof tag - 1;
            memcpy(tag, line + 1, tl); tag[tl] = 0;
            close[0] = '<'; close[1] = '/'; strlcpy(close + 2, tag, 40); strlcpy(close + strlen(close), ">", 2);
            char *body = next, *end = body ? strstr(body, close) : 0;
            if (!end) { *why = "an inline block without its end"; return -1; }
            *end = 0;
            next = strchr(end + strlen(close), '\n');
            if (next) next++;
            if (!strcmp(tag, "ca")) ca = body;
            else if (!strcmp(tag, "cert")) cert = body;
            else if (!strcmp(tag, "key")) key = body;
            else if (!strcmp(tag, "tls-auth")) { ta = body; c->tamode = 1; }
            else if (!strcmp(tag, "tls-crypt")) { ta = body; c->tamode = 2; }
            else if (!strcmp(tag, "auth-user-pass")) { aup = body; c->auth_user = 1; }
            else if (!strcmp(tag, "tls-crypt-v2")) { *why = "tls-crypt-v2: not supported"; return -1; }
            continue;
        }
        char *w[6] = { 0 };
        int n = 0;
        for (char *p = line; *p && n < 6;) {
            while (*p == ' ' || *p == '\t') *p++ = 0;
            if (!*p) break;
            if (*p == '"') { w[n++] = ++p; while (*p && *p != '"') p++; if (*p) *p++ = 0; continue; }
            w[n++] = p;
            while (*p && *p != ' ' && *p != '\t') p++;
        }
        if (!n) continue;
        const char *o = w[0];
        if (!strcmp(o, "client") || !strcmp(o, "tls-client")) client = 1;
        else if (!strcmp(o, "dev") && n >= 2) { if (!strncmp(w[1], "tap", 3)) { *why = "TAP (ethernet) tunnels: not supported"; return -1; } }
        else if (!strcmp(o, "dev-type") && n >= 2 && !strcmp(w[1], "tap")) { *why = "TAP (ethernet) tunnels: not supported"; return -1; }
        else if (!strcmp(o, "proto") && n >= 2) {
            if (strstr(w[1], "6")) { *why = "IPv6 to the server: not supported"; return -1; }
            proto_tcp = !strncmp(w[1], "tcp", 3);
        } else if ((!strcmp(o, "port") || !strcmp(o, "rport")) && n >= 2) defport = (int)strnum(w[1]);
        else if (!strcmp(o, "remote") && n >= 2 && c->nremote < 8) {
            int r = c->nremote++;
            strlcpy(c->host[r], w[1], sizeof c->host[r]);
            c->port[r] = n >= 3 ? (uint16_t)strnum(w[2]) : 0;
            c->tcp[r] = n >= 4 ? (uint8_t)(!strncmp(w[3], "tcp", 3) + 2) : 0;   /* (2, 3: given) */
        } else if (!strcmp(o, "tls-auth") || !strcmp(o, "tls-crypt")) {
            c->tamode = o[4] == 'a' ? 1 : 2;
            if (n >= 3 && c->tamode == 1) c->tadir = (int)strnum(w[2]);
        } else if (!strcmp(o, "key-direction") && n >= 2) c->tadir = (int)strnum(w[1]);
        else if (!strcmp(o, "auth") && n >= 2) {
            c->taalg = !strcmp(w[1], "SHA256") ? SHA256 : !strcmp(w[1], "SHA512") ? SHA512 : !strcmp(w[1], "SHA384") ? SHA384 : 0;
        } else if (!strcmp(o, "auth-user-pass")) c->auth_user = 1;
        else if (!strcmp(o, "remote-cert-tls") && n >= 2 && !strcmp(w[1], "server")) c->redirect |= 2;
        else if (!strcmp(o, "verify-x509-name") && n >= 2) {
            const char *v = w[1], *cn = strstr(v, "CN=");
            c->x509type = n >= 3 && !strcmp(w[2], "name-prefix") ? 2 : 1;
            if ((n < 3 || !strcmp(w[2], "subject")) && cn) {   /* a subject: its CN is checked */
                v = cn + 3;
                char *e = strchr(v, ',');
                if (e) *e = 0;
            }
            strlcpy(c->x509name, v, sizeof c->x509name);
        }
        else if (!strcmp(o, "redirect-gateway") || !strcmp(o, "route")) {
            char opt[200] = { 0 };
            for (int i = 0; i < n; i++) { if (i) strlcpy(opt + strlen(opt), " ", 2); strlcpy(opt + strlen(opt), w[i], sizeof opt - strlen(opt)); }
            if (c->nroutes < 16) {                       /* kept as the file's routes */
                uint32_t a, b;
                if (*o == 'r' && o[1] == 'e') { c->route[c->nroutes][0] = c->route[c->nroutes][1] = 0; c->nroutes++; }
                else if (n >= 2 && !vip(w[1], &a, 0)) {
                    b = n >= 3 && !vip(w[2], &b, 0) ? b : 0xffffffff;
                    c->route[c->nroutes][0] = a & b; c->route[c->nroutes++][1] = b;
                }
            }
        } else if (!strcmp(o, "secret")) { *why = "static keys (secret): not supported, TLS only"; return -1; }
        else if (!strcmp(o, "tls-crypt-v2")) { *why = "tls-crypt-v2: not supported"; return -1; }
        else if (!strcmp(o, "http-proxy") || !strcmp(o, "socks-proxy")) { *why = "proxies: not supported"; return -1; }
        else if (!strcmp(o, "ca") || !strcmp(o, "cert") || !strcmp(o, "key")) {
            if (n >= 2 && strcmp(w[1], "[inline]")) {
                char *f = file_get(w[1], 0);       /* (import puts them in the file) */
                if (!f) { *why = "a certificate or key file it names: cannot read it"; return -1; }
                if (*o == 'c' && o[1] == 'a') ca = f; else if (*o == 'c') cert = f; else key = f;
            }
        }
    }
    if (!client) { *why = "not a client's file (client, or tls-client)"; return -1; }
    if (!c->nremote) { *why = "no remote: the server"; return -1; }
    for (int i = 0; i < c->nremote; i++) {
        if (!c->port[i]) c->port[i] = (uint16_t)defport;
        c->tcp[i] = c->tcp[i] ? c->tcp[i] - 2 : (uint8_t)proto_tcp;
    }
    if (!ca || pem(&c->ca, &c->calen, ca, "CERTIFICATE")) { *why = "no CA certificate (ca)"; return -1; }
    if (cert && pem(&c->cert, &c->certlen, cert, "CERTIFICATE")) { *why = "cert: no certificate in it"; return -1; }
    if (key && strstr(key, "ENCRYPTED")) { *why = "an encrypted private key: not supported (openssl pkey -in KEY -out PLAIN)"; return -1; }
    if (key && pem(&c->key, &c->keylen, key, 0)) { *why = "key: no private key in it"; return -1; }
    if (cert && !key) { *why = "cert without its key"; return -1; }
    if (c->tamode && (!ta || hexkey(c->ta, ta))) { *why = c->tamode == 1 ? "tls-auth: no static key" : "tls-crypt: no static key"; return -1; }
    if (c->tamode == 2) c->tadir = 1;
    if (aup) {                                           /* inline: the user, then the password */
        char *nl = strchr(aup, '\n');
        if (nl) *nl = 0;
        strlcpy(c->user, aup, sizeof c->user);
        if (nl) { char *e = strchr(nl + 1, '\n'); if (e) *e = 0; strlcpy(c->pass, nl + 1, sizeof c->pass); }
    }
    return 0;
}
