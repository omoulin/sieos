/*
 * smb.c - Windows / Samba shares (SMB2, docs/files.md): the dialects 2.0.2
 * and 2.1 over TCP (port 445), a login with NTLMv2 (MS-NLMP) inside SPNEGO
 * (RFC 4178), every message signed (HMAC-SHA-256) once logged in, and a
 * server's shares listed through its "srvsvc" pipe (DCE/RPC, NetrShareEnum
 * level 1). No SMB 1, no SMB 3 encryption (a share that requires it is
 * refused), no Kerberos.
 *
 *   files ──CREATE / QUERY_DIRECTORY / READ / WRITE / SET_INFO / CLOSE──► server
 *
 * One connection per server and user, kept between commands (one session,
 * a tree per share); a connection the server dropped is made again once.
 * Requests go one at a time, each waiting for its answer (an interim
 * STATUS_PENDING is waited past).
 *
 * Part of SIEOS. (c) Olivier Moulin. SPDX-License-Identifier: GPL-3.0-only
 */
#include "files.h"

#define TMO   30000                     /* ms: one answer */
#define CHUNK 65536                     /* the most read or written in one request */

enum { NEGOTIATE, SESSION_SETUP, LOGOFF, TREE_CONNECT, TREE_DISCONNECT, CREATE, CLOSE, FLUSH, READ, WRITE,
       LOCK, IOCTL, CANCEL, ECHO, QUERY_DIRECTORY, CHANGE_NOTIFY, QUERY_INFO, SET_INFO };
#define ST_PENDING      0x00000103u
#define ST_MORE         0xC0000016u     /* STATUS_MORE_PROCESSING_REQUIRED */
#define ST_NO_MORE      0x80000006u     /* STATUS_NO_MORE_FILES */
#define ST_OVERFLOW     0x80000005u     /* STATUS_BUFFER_OVERFLOW (a pipe: more to read) */
#define ST_EOF          0xC0000011u
#define F_SIGNED 8

static void put16(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void put32(uint8_t *p, uint32_t v) { put16(p, v); put16(p + 2, v >> 16); }
static void put64(uint8_t *p, uint64_t v) { put32(p, (uint32_t)v); put32(p + 4, (uint32_t)(v >> 32)); }
static uint32_t get16(const uint8_t *p) { return p[0] | p[1] << 8; }
static uint32_t get32(const uint8_t *p) { return get16(p) | get16(p + 2) << 16; }
static uint64_t get64(const uint8_t *p) { return get32(p) | (uint64_t)get32(p + 4) << 32; }

typedef struct {
    int used;
    char host[128], user[64], domain[64];
    uint16_t port;
    long sock;
    uint64_t mid, sid;
    uint32_t dialect, maxread, maxwrite, maxtrans;
    int sign;
    uint8_t key[16];                    /* the session's signing key */
    struct { char name[96]; uint32_t tid; } tree[8];
    int ntree;
} conn_t;
static conn_t cn[4];

static uint8_t pkt[4 + 64 + CHUNK + 512];    /* the request being made */
static uint8_t rsp[4 + 64 + CHUNK + 512];    /* the last answer */
static uint32_t status;                      /* its NTSTATUS */

static const struct { uint32_t st; int e; const char *s; } stw[] = {
    { 0xC0000022, -EACCES, "access denied" }, { 0xC0000034, -ENOENT, "no such file or folder" },
    { 0xC000003A, -ENOENT, "no such folder" }, { 0xC0000035, -EEXIST, "it already exists" },
    { 0xC000006D, -EPERM, "wrong user name or password" }, { 0xC00000CC, -ENOENT, "no such share" },
    { 0xC0000101, -ENOTEMPTY, "the folder is not empty" }, { 0xC00000BA, -EISDIR, "it is a folder" },
    { 0xC0000103, -ENOTDIR, "not a folder" }, { 0xC0000043, -EBUSY, "in use by another program" },
    { 0xC000007F, -ENOSPC, "the disk is full" }, { 0xC0000072, -EPERM, "the account is disabled" },
    { 0xC0000071, -EPERM, "the password has expired" }, { 0xC0000033, -EINVAL, "a name it does not take" },
    { 0xC00000BB, -ENOSYS, "the server does not do that" }, { 0xC0000056, -EBUSY, "being deleted" },
    { 0xC00000A2, -EROFS, "write protected" }, { 0xC0000203, -EPIPE, "session ended" },
    { 0xC000035C, -EPIPE, "session expired" },
};
static long fail(uint32_t st)
{
    for (size_t i = 0; i < sizeof stw / sizeof *stw; i++)
        if (stw[i].st == st) { say_why("%s", stw[i].s); return stw[i].e; }
    say_why("the server says NTSTATUS %x", st);
    return -EIO;
}

/* ---- Messages: a header, a body; signed once logged in. */
static void drop(conn_t *c)
{
    if (c->sock > 0) net_close(c->sock);
    memset(c, 0, sizeof *c);
}
static long recv_all(long s, uint8_t *p, size_t n)
{
    while (n) {
        long r = net_recv(s, p, n, TMO);
        if (r <= 0) return r ? r : -EPIPE;
        p += r; n -= (size_t)r;
    }
    return 0;
}
static uint8_t *body(conn_t *c, int cmd, uint32_t tid)   /* a new request: its header made -> its body */
{
    uint8_t *h = pkt + 4;
    memset(h, 0, 64);
    memcpy(h, "\xfeSMB", 4);
    put16(h + 4, 64);
    put16(h + 6, c->dialect >= 0x210 ? 1 : 0);              /* CreditCharge */
    put16(h + 12, cmd);
    put16(h + 14, 64);                                        /* credits asked */
    put64(h + 24, c->mid++);
    put32(h + 36, tid);
    put64(h + 40, c->sid);
    return h + 64;
}
static void sign(const uint8_t *key, uint8_t *m, size_t n, uint8_t out[16])
{
    uint8_t sig[32];
    memset(m + 48, 0, 16);
    hmac(SHA256, sig, key, 16, m, n);
    memcpy(out, sig, 16);
}
/* Send the request (blen bytes of body) and wait for its answer -> its body (and *rn), or 0. */
static uint8_t *call(conn_t *c, size_t blen, size_t *rn, long *err)
{
    uint8_t *h = pkt + 4;
    size_t n = 64 + blen;
    uint64_t mid = get64(h + 24);
    pkt[0] = 0; pkt[1] = (uint8_t)(n >> 16); pkt[2] = (uint8_t)(n >> 8); pkt[3] = (uint8_t)n;
    if (c->sign) { put32(h + 16, get32(h + 16) | F_SIGNED); sign(c->key, h, n, h + 48); }
    long e = net_send(c->sock, pkt, 4 + n);
    for (; e >= 0; ) {
        uint8_t l[4];
        if ((e = recv_all(c->sock, l, 4)) < 0) break;
        size_t m = (size_t)l[1] << 16 | l[2] << 8 | l[3];
        if (m < 64 || m > sizeof rsp - 4) { e = -EPROTO; break; }
        if ((e = recv_all(c->sock, rsp + 4, m)) < 0) break;
        uint8_t *a = rsp + 4;
        if (memcmp(a, "\xfeSMB", 4) || get64(a + 24) != mid) { e = -EPROTO; break; }
        status = get32(a + 8);
        if (status == ST_PENDING && (get32(a + 16) & 2)) continue;   /* (interim: the real answer follows) */
        if (c->sign && status != ST_MORE) {
            uint8_t want[16], got[16];
            memcpy(got, a + 48, 16);
            sign(c->key, a, m, want);
            if (!(get32(a + 16) & F_SIGNED) || !ct_equal(want, got, 16)) { say_why("an answer was not signed by the server"); e = -EPROTO; break; }
        }
        *rn = m - 64;
        return a + 64;
    }
    if (e != -EPROTO) say_why("the connection to %s was lost", c->host);
    *err = e;
    drop(c);
    return 0;
}

/* ---- NTLMv2 (MS-NLMP) in SPNEGO (RFC 4178). */
static const uint8_t NTLM_OID[] = { 0x06, 0x0a, 0x2b, 0x06, 0x01, 0x04, 0x01, 0x82, 0x37, 0x02, 0x02, 0x0a };
static size_t der(uint8_t *p, int tag, size_t n)         /* a tag and its length at p -> header size */
{
    p[0] = (uint8_t)tag;
    if (n < 128) { p[1] = (uint8_t)n; return 2; }
    if (n < 256) { p[1] = 0x81; p[2] = (uint8_t)n; return 3; }
    p[1] = 0x82; p[2] = (uint8_t)(n >> 8); p[3] = (uint8_t)n; return 4;
}
static size_t hlen(size_t n) { return n < 128 ? 2 : n < 256 ? 3 : 4; }
/* Wrap a token: wrap(out, inner, n, tags...) from the outside in: each tag around the rest. */
static size_t wrap(uint8_t *out, const uint8_t *in, size_t n, const int *tags, int nt)
{
    size_t len[8], t = n;
    for (int i = nt - 1; i >= 0; i--) { len[i] = t; t += hlen(t); }
    uint8_t *p = out;
    for (int i = 0; i < nt; i++) p += der(p, tags[i], len[i]);
    memmove(p, in, n);
    return (size_t)(p - out) + n;
}
static const uint8_t *der_in(const uint8_t *p, const uint8_t *end, int tag, size_t *n)   /* into a tag -> its content */
{
    if (p + 2 > end || p[0] != tag) return 0;
    size_t l = p[1], h = 2;
    if (l & 0x80) { int k = l & 0x7f; if (k > 3 || p + 2 + k > end) return 0; l = 0; for (int i = 0; i < k; i++) l = l << 8 | p[2 + i]; h += k; }
    if (p + h + l > end) return 0;
    *n = l;
    return p + h;
}
static const uint8_t *der_skip(const uint8_t *p, const uint8_t *end)   /* past any one element */
{
    size_t n;
    const uint8_t *c = der_in(p, end, p < end ? p[0] : -1, &n);
    return c ? c + n : 0;
}
/* The NTLMSSP token in a server's NegTokenResp (or a raw one) -> it, *n. */
static const uint8_t *spnego_token(const uint8_t *p, size_t len, size_t *n)
{
    const uint8_t *end = p + len;
    if (len >= 8 && !memcmp(p, "NTLMSSP", 8)) { *n = len; return p; }
    size_t l;
    if (!(p = der_in(p, end, 0xa1, &l)) || !(p = der_in(p, p + l, 0x30, &l))) return 0;
    for (end = p + l; p && p < end; p = der_skip(p, end))
        if (p[0] == 0xa2) { const uint8_t *t = der_in(p, end, 0xa2, &l); return t ? der_in(t, t + l, 0x04, n) : 0; }
    return 0;
}
static void rc4(const uint8_t *key, size_t kn, uint8_t *d, size_t n)
{
    uint8_t s[256], j = 0;
    for (int i = 0; i < 256; i++) s[i] = (uint8_t)i;
    for (int i = 0; i < 256; i++) { j = (uint8_t)(j + s[i] + key[i % kn]); uint8_t t = s[i]; s[i] = s[j]; s[j] = t; }
    uint8_t a = 0; j = 0;
    for (size_t k = 0; k < n; k++) {
        a++; j = (uint8_t)(j + s[a]);
        uint8_t t = s[a]; s[a] = s[j]; s[j] = t;
        d[k] ^= s[(uint8_t)(s[a] + s[j])];
    }
    wipe(s, sizeof s);
}
/* NTLM's signature (MS-NLMP 3.4.4.2, extended session security, key exchange), client to server, sequence 0. */
static void ntlm_key(uint8_t out[16], const uint8_t key[16], const char *magic)
{
    md5_t m;
    md5_init(&m, 0);
    md5_update(&m, key, 16);
    md5_update(&m, magic, strlen(magic) + 1);
    md5_final(&m, out);
}
static void ntlm_sign(uint8_t out[16], const uint8_t key[16], const uint8_t *msg, size_t n)
{
    uint8_t sk[16], ek[16], h[16];
    static uint8_t buf[256];
    ntlm_key(sk, key, "session key to client-to-server signing key magic constant");
    ntlm_key(ek, key, "session key to client-to-server sealing key magic constant");
    memset(buf, 0, 4);
    if (n > sizeof buf - 4) n = sizeof buf - 4;
    memcpy(buf + 4, msg, n);
    hmac_md5(h, sk, 16, buf, 4 + n);
    rc4(ek, 16, h, 8);
    memset(out, 0, 16);
    out[0] = 1;
    memcpy(out + 4, h, 8);
    wipe(sk, 16); wipe(ek, 16);
}
#define NFLAGS (0x00000001 | 0x00000004 | 0x00000010 | 0x00000200 | 0x00008000 | 0x00080000 | 0x00800000 | \
                0x02000000 | 0x20000000 | 0x40000000 | 0x80000000)   /* unicode, target, sign, NTLM, always sign,
                                         extended session security, target info, version, 128, key exchange, 56 */
static void field(uint8_t *m, int at, size_t *off, const void *d, size_t n)   /* a payload field (len, max, offset) */
{
    put16(m + at, (uint32_t)n); put16(m + at + 2, (uint32_t)n); put32(m + at + 4, (uint32_t)*off);
    memcpy(m + *off, d, n);
    *off += n;
}

static long session_setup(conn_t *c, const loc_t *l, const uint8_t *tok, size_t tn, uint8_t **out, size_t *on)
{
    uint8_t *b = body(c, SESSION_SETUP, 0);
    put16(b, 25); b[3] = 1;                                   /* SecurityMode: signing enabled */
    put16(b + 12, 64 + 24); put16(b + 14, (uint32_t)tn);
    memcpy(b + 24, tok, tn);
    size_t rn; long e = 0;
    uint8_t *a = call(c, 24 + tn, &rn, &e);
    (void)l;
    if (!a) return e;
    if (status != 0 && status != ST_MORE) return fail(status);
    c->sid = get64(rsp + 4 + 40);
    size_t so = get16(a + 4), sl = get16(a + 6);
    if (so < 64 || so - 64 + sl > rn) return -EPROTO;
    *out = a + so - 64; *on = sl;
    return get16(a + 2);                                      /* SessionFlags: 1 guest, 2 anonymous */
}

static long login(conn_t *c, const loc_t *l)
{
    static uint8_t neg[64], chal[1024], au[2048], tok[2400];
    uint8_t ver[8] = { 10, 0, 0x61, 0x4a, 0, 0, 0, 15 };   /* (a Windows 10 version, NTLM revision 15) */
    int anon = !l->user[0];
    memset(neg, 0, 40);
    memcpy(neg, "NTLMSSP", 8); neg[8] = 1;
    put32(neg + 12, NFLAGS | (anon ? 0x800 : 0));
    memcpy(neg + 32, ver, 8);
    /* NegTokenInit: [APPLICATION 0] { OID spnego, [0] { SEQUENCE { [0] SEQUENCE { ntlm }, [2] OCTET STRING token } } } */
    uint8_t mt[32];
    size_t mn = wrap(mt, NTLM_OID, sizeof NTLM_OID, (const int[]){ 0xa0, 0x30 }, 2);
    uint8_t inner[160];
    memcpy(inner, mt, mn);
    size_t in = mn + wrap(inner + mn, neg, 40, (const int[]){ 0xa2, 0x04 }, 2);
    uint8_t seq[200];
    size_t sn = wrap(seq, inner, in, (const int[]){ 0xa0, 0x30 }, 2);
    uint8_t all[240];
    memcpy(all, "\x06\x06\x2b\x06\x01\x05\x05\x02", 8);
    memcpy(all + 8, seq, sn);
    size_t tn = wrap(tok, all, 8 + sn, (const int[]){ 0x60 }, 1);

    uint8_t *r; size_t rl;
    long e = session_setup(c, l, tok, tn, &r, &rl);
    if (e < 0) return e;
    if (status != ST_MORE) return -EPROTO;
    size_t cn_;
    const uint8_t *ch = spnego_token(r, rl, &cn_);
    if (!ch || cn_ < 48 || cn_ > sizeof chal || memcmp(ch, "NTLMSSP", 8) || get32(ch + 8) != 2) { say_why("the server's challenge is not NTLM"); return -EPROTO; }
    memcpy(chal, ch, cn_);
    uint32_t flags = get32(chal + 20) & (NFLAGS | 0x800);
    const uint8_t *sc = chal + 24;
    size_t tio = get32(chal + 44), til = get16(chal + 40), tno = get32(chal + 16), tnl = get16(chal + 12);
    if (tio + til > cn_ || tno + tnl > cn_) return -EPROTO;

    /* The answer: NTLMv2 (MS-NLMP 3.3.2) */
    uint8_t u[512], nt[16], v2[16], proof[16], base[16], key[16], enc[16], cc[8];
    size_t un = utf16_of(u, sizeof u, l->user);
    for (size_t i = 0; i < un; i += 2) if (u[i] >= 'a' && u[i] <= 'z' && !u[i + 1]) u[i] -= 32;   /* the user in capitals */
    char dom[64];
    if (l->domain[0]) strlcpy(dom, l->domain, sizeof dom);
    else utf8_of(dom, sizeof dom, chal + tno, tnl);         /* (none given: the server's own) */
    size_t dn = utf16_of(u + un, sizeof u - un, dom);
    size_t pn = utf16_of(u + un + dn, sizeof u - un - dn, l->pass);
    md4(nt, u + un + dn, pn);
    hmac_md5(v2, nt, 16, u, un + dn);
    static uint8_t blob[1200];                              /* server challenge, then the temp structure */
    memcpy(blob, sc, 8);
    uint8_t *t = blob + 8;
    memset(t, 0, 28);
    t[0] = t[1] = 1;
    sys_random(cc, 8);
    memcpy(t + 16, cc, 8);
    size_t q = 28, hasts = 0;
    for (size_t i = 0; i + 4 <= til; ) {                    /* the server's pairs, its time; and "a MIC follows" */
        const uint8_t *av = chal + tio + i;
        uint32_t id = get16(av), len = get16(av + 2);
        if (i + 4 + len > til || id == 0) break;
        if (id == 7 && len == 8) { memcpy(t + 8, av + 4, 8); hasts = 1; }
        if (id != 6 && q + 4 + len < sizeof blob - 40) { memcpy(t + q, av, 4 + len); q += 4 + len; }
        i += 4 + len;
    }
    if (hasts) { put16(t + q, 6); put16(t + q + 2, 4); put32(t + q + 4, 2); q += 8; }
    else { int64_t ns = sys_time(0); put64(t + 8, (uint64_t)(ns > 0 ? ns : 0) / 100 + 116444736000000000ULL); }
    memset(t + q, 0, 8); q += 8;                            /* MsvAvEOL, then 4 bytes of 0 */
    hmac_md5(proof, v2, 16, blob, 8 + q);
    hmac_md5(base, v2, 16, proof, 16);
    sys_random(key, 16);                                    /* the exported session key, sent encrypted by base */
    memcpy(enc, key, 16);
    rc4(base, 16, enc, 16);
    if (anon) memset(key, 0, 16);

    memset(au, 0, 88);
    memcpy(au, "NTLMSSP", 8); au[8] = 3;
    size_t off = 88;
    uint8_t lm[24] = { 0 };
    static uint8_t ntr[1216];
    memcpy(ntr, proof, 16); memcpy(ntr + 16, t, q);
    field(au, 12, &off, lm, anon ? 1 : 24);
    field(au, 20, &off, ntr, anon ? 0 : 16 + q);
    field(au, 28, &off, u + un, anon ? 0 : dn);
    field(au, 36, &off, u, anon ? 0 : un);
    field(au, 44, &off, "S\0I\0E\0O\0S\0", 10);
    field(au, 52, &off, enc, anon ? 0 : 16);
    put32(au + 60, anon ? flags & ~0x40000000u : flags);
    memcpy(au + 64, ver, 8);
    if (!anon) {                                            /* the MIC: over the three messages */
        uint8_t mic[16];
        static uint8_t all3[3200];
        if (40 + cn_ + off > sizeof all3) return -EPROTO;
        memcpy(all3, neg, 40); memcpy(all3 + 40, chal, cn_); memcpy(all3 + 40 + cn_, au, off);
        hmac_md5(mic, key, 16, all3, 40 + cn_ + off);
        memcpy(au + 72, mic, 16);
    }
    wipe(nt, 16); wipe(v2, 16); wipe(base, 16); wipe(u, sizeof u);
    /* NegTokenResp: [1] { SEQUENCE { [2] OCTET STRING token, [3] OCTET STRING mechListMIC } }:
     * the MIC (MS-SPNG 3.1.5.1) is NTLM's signature of the mechanism list sent first */
    static uint8_t seq2[2400];
    size_t s2 = wrap(seq2, au, off, (const int[]){ 0xa2, 0x04 }, 2);
    if (!anon) {
        uint8_t ml[16];
        ntlm_sign(ml, key, mt + 2, mn - 2);
        s2 += wrap(seq2 + s2, ml, 16, (const int[]){ 0xa3, 0x04 }, 2);
    }
    tn = wrap(tok, seq2, s2, (const int[]){ 0xa1, 0x30 }, 2);
    e = session_setup(c, l, tok, tn, &r, &rl);
    if (e < 0) { wipe(key, 16); return e; }
    if (status) { wipe(key, 16); return fail(status); }
    int guest = (e & 3) != 0;
    memcpy(c->key, key, 16);
    wipe(key, 16);
    c->sign = !guest && !anon;
    return 0;
}

static conn_t *connect_to(const loc_t *l, long *err)
{
    uint16_t port = l->port ? l->port : 445;
    for (int i = 0; i < 4; i++)
        if (cn[i].used && cn[i].port == port && !strcmp(cn[i].host, l->host) && !strcmp(cn[i].user, l->user) &&
            !strcmp(cn[i].domain, l->domain)) return &cn[i];
    conn_t *c = 0;
    for (int i = 0; i < 4 && !c; i++) if (!cn[i].used) c = &cn[i];
    if (!c) { c = &cn[0]; drop(c); }
    uint32_t ip;
    long e = net_resolve(l->host, &ip, 0);
    if (e < 0) { say_why("no such server: %s", l->host); *err = e; return 0; }
    if ((e = net_connect(ip, port, 0)) < 0) { say_why("%s does not answer on port %d", l->host, port); *err = e; return 0; }
    memset(c, 0, sizeof *c);
    c->used = 1; c->sock = e; c->port = port;
    strlcpy(c->host, l->host, sizeof c->host); strlcpy(c->user, l->user, sizeof c->user); strlcpy(c->domain, l->domain, sizeof c->domain);
    uint8_t *b = body(c, NEGOTIATE, 0);
    memset(b, 0, 40);
    put16(b, 36); put16(b + 2, 2); put16(b + 4, 1);               /* 2 dialects; signing enabled */
    sys_random(b + 12, 16);                                 /* ClientGuid */
    put16(b + 36, 0x202); put16(b + 38, 0x210);
    size_t rn;
    uint8_t *a = call(c, 40, &rn, &e);
    if (!a) { *err = e; return 0; }
    if (status || rn < 64) { *err = status ? fail(status) : -EPROTO; drop(c); return 0; }
    c->dialect = get16(a + 4);
    if (c->dialect != 0x202 && c->dialect != 0x210) { say_why("the server wants another SMB version (%x)", c->dialect); *err = -EPROTO; drop(c); return 0; }
    c->maxtrans = get32(a + 28); c->maxread = get32(a + 32); c->maxwrite = get32(a + 36);
    if ((e = login(c, l)) < 0) { *err = e; drop(c); return 0; }
    return c;
}

static long tree(conn_t *c, const char *share, uint32_t *tid)
{
    for (int i = 0; i < c->ntree; i++) if (!strcmp(c->tree[i].name, share)) { *tid = c->tree[i].tid; return 0; }
    char path[256];
    strlcpy(path, "\\\\", sizeof path);
    strlcpy(path + 2, c->host, sizeof path - 2);
    strlcpy(path + strlen(path), "\\", 2);
    strlcpy(path + strlen(path), share, sizeof path - strlen(path));
    uint8_t *b = body(c, TREE_CONNECT, 0);
    size_t n = utf16_of(b + 8, 600, path);
    put16(b, 9); put16(b + 4, 64 + 8); put16(b + 6, (uint32_t)n);
    size_t rn; long e = 0;
    uint8_t *a = call(c, 8 + n, &rn, &e);
    if (!a) return e;
    if (status) return fail(status);
    if (rn >= 16 && (get32(a + 4) & 0x8000)) { say_why("the share wants SMB 3 encryption"); return -ENOSYS; }
    *tid = get32(rsp + 4 + 36);
    if (c->ntree < 8) { strlcpy(c->tree[c->ntree].name, share, sizeof c->tree[0].name); c->tree[c->ntree++].tid = *tid; }
    return 0;
}

/* ---- Files: CREATE (open), CLOSE, READ, WRITE, SET_INFO. */
typedef struct { conn_t *c; uint32_t tid; uint8_t fid[16]; uint64_t off, size; int write; } fh_t;
static fh_t fhs[4];

static size_t smb_path(uint8_t *out, size_t cap, const char *p)   /* "a/b" -> UTF-16 "a\b" */
{
    size_t n = utf16_of(out, cap, p);
    for (size_t i = 0; i < n; i += 2) if (out[i] == '/' && !out[i + 1]) out[i] = '\\';
    return n;
}
/* Open l: access, disposition, options -> fid (and the file's size, times...). */
static long create(conn_t *c, uint32_t tid, const char *path, uint32_t access, uint32_t disp, uint32_t opts,
                   uint32_t attrs, uint8_t fid[16], fent_t *e)
{
    uint8_t *b = body(c, CREATE, tid);
    memset(b, 0, 56);
    put16(b, 57); put32(b + 4, 2);                              /* impersonation */
    put32(b + 24, access); put32(b + 28, attrs); put32(b + 32, 7); put32(b + 36, disp); put32(b + 40, opts);
    size_t n = smb_path(b + 56, 1500, path);
    put16(b + 44, 64 + 56); put16(b + 46, (uint32_t)n);
    if (!n) b[56] = 0;
    size_t rn; long er = 0;
    uint8_t *a = call(c, 56 + (n ? n : 1), &rn, &er);
    if (!a) return er;
    if (status) return fail(status);
    if (rn < 88) return -EPROTO;
    memcpy(fid, a + 64, 16);
    if (e) { e->size = get64(a + 48); e->dir = (get32(a + 56) & 0x10) != 0; e->mtime = filetime_s(get64(a + 24)); }
    return 0;
}
static long close_fid(conn_t *c, uint32_t tid, const uint8_t fid[16])
{
    uint8_t *b = body(c, CLOSE, tid);
    memset(b, 0, 24);
    put16(b, 24); memcpy(b + 8, fid, 16);
    size_t rn; long e = 0;
    if (!call(c, 24, &rn, &e)) return e;
    return status ? fail(status) : 0;
}

/* Each operation: the connection and the share's tree; a connection the
 * server had closed (idle) is made again once. */
#define WITH(l, body_) \
    for (int try_ = 0; try_ < 2; try_++) { \
        long e_ = 0; conn_t *c = connect_to(l, &e_); uint32_t tid = 0; \
        if (!c) return e_; \
        if ((l)->share[0] && (e_ = tree(c, (l)->share, &tid)) < 0) { if (e_ == -EPIPE && !try_) continue; return e_; } \
        long r_ = (body_); \
        if (r_ == -EPIPE && !try_) { if (c->used) drop(c); continue; } \
        return r_; \
    } \
    return -EPIPE;

/* ---- Shares: \PIPE\srvsvc, DCE/RPC bind, NetrShareEnum (opnum 15), level 1. */
static long shares(conn_t *c, each_fn f, void *ctx)
{
    uint32_t tid; uint8_t fid[16];
    long e = tree(c, "IPC$", &tid);
    if (e < 0) return e;
    if ((e = create(c, tid, "srvsvc", 0x0012019f, 1, 0, 0, fid, 0)) < 0) return e;
    static uint8_t rpc[1024];
    /* bind: srvsvc 4b324fc8-1670-01d3-1278-5a47bf6ee188 v3, NDR 8a885d04-1ceb-11c9-9fe8-08002b104860 v2 */
    static const uint8_t bind[72] = {
        5, 0, 11, 3, 0x10, 0, 0, 0, 72, 0, 0, 0, 1, 0, 0, 0, 0xb8, 0x10, 0xb8, 0x10, 0, 0, 0, 0,
        1, 0, 0, 0, 0, 0, 1, 0,
        0xc8, 0x4f, 0x32, 0x4b, 0x70, 0x16, 0xd3, 0x01, 0x12, 0x78, 0x5a, 0x47, 0xbf, 0x6e, 0xe1, 0x88, 3, 0, 0, 0,
        0x04, 0x5d, 0x88, 0x8a, 0xeb, 0x1c, 0xc9, 0x11, 0x9f, 0xe8, 0x08, 0x00, 0x2b, 0x10, 0x48, 0x60, 2, 0, 0, 0 };
    /* the request: \\host, level 1, an empty container, all of them, a resume handle */
    size_t sn = utf16_of(rpc + 200, 300, c->host) / 2 + 1, q = 24;
    uint8_t *s = rpc;
    memset(s, 0, 24);
    memcpy(s, "\x05\x00\x00\x03\x10\x00\x00\x00", 8);
    put32(s + 12, 2);                                          /* call id */
    put16(s + 22, 15);                                         /* opnum */
    put32(s + q, 0x20000); put32(s + q + 4, (uint32_t)sn); put32(s + q + 8, 0); put32(s + q + 12, (uint32_t)sn); q += 16;
    memmove(s + q, rpc + 200, 2 * sn); s[q + 2 * sn - 2] = s[q + 2 * sn - 1] = 0; q += 2 * sn;
    while (q & 3) s[q++] = 0;
    put32(s + q, 1); put32(s + q + 4, 1); put32(s + q + 8, 0x20004); put32(s + q + 12, 0); put32(s + q + 16, 0);
    put32(s + q + 20, 0xffffffff); put32(s + q + 24, 0x20008); put32(s + q + 28, 0); q += 32;
    put16(s + 8, (uint32_t)q); put32(s + 16, (uint32_t)(q - 24));
    /* bind, then the call (FSCTL_PIPE_TRANSCEIVE), the answer in pieces if long */
    static uint8_t out[CHUNK];
    size_t on = 0;
    for (int step = 0; step < 2 && e >= 0; step++) {
        uint8_t *b = body(c, IOCTL, tid);
        memset(b, 0, 56);
        const uint8_t *in = step ? s : bind; size_t inl = step ? q : 72;
        put16(b, 57); put32(b + 4, 0x0011C017); memcpy(b + 8, fid, 16);
        put32(b + 24, 64 + 56); put32(b + 28, (uint32_t)inl); put32(b + 36, 0); put32(b + 40, 0); put32(b + 44, CHUNK - 1024);
        put32(b + 48, 1);                                      /* an FSCTL */
        memcpy(b + 56, in, inl);
        size_t rn; uint8_t *a = call(c, 56 + inl, &rn, &e);
        if (!a) return e;
        if (status && status != ST_OVERFLOW) { e = fail(status); break; }
        size_t oo = get32(a + 32), ol = get32(a + 36);
        if (oo < 64 || oo - 64 + ol > rn) { e = -EPROTO; break; }
        if (!step) { if (ol < 3 || a[oo - 64 + 2] != 12) { say_why("the server refused the share list"); e = -EPROTO; } continue; }
        memcpy(out, a + oo - 64, ol); on = ol;
        while (status == ST_OVERFLOW && on < sizeof out) {     /* the rest: READ */
            uint8_t *rb = body(c, READ, tid);
            memset(rb, 0, 49);
            put16(rb, 49); rb[2] = 0x50; put32(rb + 4, (uint32_t)(sizeof out - on > 4096 ? 4096 : sizeof out - on)); memcpy(rb + 16, fid, 16);
            uint8_t *ra = call(c, 49, &rn, &e);
            if (!ra) return e;
            if (status && status != ST_OVERFLOW) break;
            size_t dl = get32(ra + 4), dof = ra[2];
            if (dof < 64 || dof - 64 + dl > rn || on + dl > sizeof out) break;
            memcpy(out + on, ra + dof - 64, dl); on += dl;
        }
    }
    close_fid(c, tid, fid);
    if (e < 0) return e;
    /* the answer's stub (one fragment): level, switch, container: count, array: { name*, type, remark* }..., strings */
    if (on < 24 + 20 || out[2] != 2) return -EPROTO;
    const uint8_t *p = out + 24, *end = out + (get16(out + 8) < on ? get16(out + 8) : on);
    if (p + 20 > end) return -EPROTO;
    uint32_t count = get32(p + 12);
    p += 20;
    if (!get32(p - 4) || count > 4096) return count ? -EPROTO : 0;
    p += 4;                                                  /* (the array's size) */
    const uint8_t *ents = p;
    if (p + 12 * (size_t)count > end) return -EPROTO;
    p += 12 * count;
    for (uint32_t i = 0; i < count; i++) {
        fent_t fe;
        memset(&fe, 0, sizeof fe);
        for (int k = 0; k < 2; k++) {                       /* the name, then the remark */
            if (!get32(ents + 12 * i + (k ? 8 : 0))) continue;
            if (p + 12 > end) return -EPROTO;
            size_t n = get32(p + 8);
            p += 12;
            if (p + 2 * n > end) return -EPROTO;
            if (!k) utf8_of(fe.name, sizeof fe.name, p, n ? 2 * (n - 1) : 0);
            p += (2 * n + 3) & ~(size_t)3;
        }
        uint32_t type = get32(ents + 12 * i + 4);
        if ((type & 0xffff) != 0 || (type & 0x80000000) || !fe.name[0]) continue;   /* folders only, not the hidden ones */
        fe.dir = 1;
        if (f(&fe, ctx)) break;
    }
    return 0;
}

/* ---- The operations. */
static long do_list(conn_t *c, uint32_t tid, loc_t *l, each_fn f, void *ctx)
{
    if (!l->share[0]) return shares(c, f, ctx);
    uint8_t fid[16];
    long e = create(c, tid, l->path, 0x00100081, 1, 1, 0, fid, 0);
    if (e < 0) return e;
    static uint8_t buf[CHUNK];
    int stop = 0;
    for (int first = 1; !stop; first = 0) {
        uint8_t *b = body(c, QUERY_DIRECTORY, tid);
        memset(b, 0, 32);
        put16(b, 33); b[2] = 1; b[3] = first;                  /* FileDirectoryInformation; restart the first time */
        memcpy(b + 8, fid, 16);
        put16(b + 24, 64 + 32); put16(b + 26, 2); put32(b + 28, CHUNK - 1024);
        b[32] = '*'; b[33] = 0;
        size_t rn; uint8_t *a = call(c, 34, &rn, &e);
        if (!a) return e;
        if (status == ST_NO_MORE) break;
        if (status) { e = fail(status); break; }
        size_t oo = get16(a + 2), ol = get32(a + 4);
        if (oo < 64 || oo - 64 + ol > rn) { e = -EPROTO; break; }
        memcpy(buf, a + oo - 64, ol);
        for (size_t i = 0; i + 64 <= ol; ) {
            const uint8_t *d = buf + i;
            size_t nl = get32(d + 60), next = get32(d);
            if (64 + nl > ol - i) break;
            fent_t fe;
            utf8_of(fe.name, sizeof fe.name, d + 64, nl);
            fe.dir = (get32(d + 56) & 0x10) != 0;
            fe.size = fe.dir ? 0 : get64(d + 40);
            fe.mtime = filetime_s(get64(d + 24));
            if (strcmp(fe.name, ".") && strcmp(fe.name, "..") && f(&fe, ctx)) { stop = 1; break; }
            if (!next) break;
            i += next;
        }
    }
    long ce = close_fid(c, tid, fid);
    return e < 0 ? e : ce == -EPIPE ? 0 : ce;
}
static long smb_list(loc_t *l, each_fn f, void *ctx) { WITH(l, do_list(c, tid, l, f, ctx)) }

static long do_stat(conn_t *c, uint32_t tid, loc_t *l, fent_t *e)
{
    uint8_t fid[16];
    memset(e, 0, sizeof *e);
    const char *bn = strrchr(l->path, '/');
    strlcpy(e->name, bn ? bn + 1 : l->path, sizeof e->name);
    if (!l->share[0] || !l->path[0]) { e->dir = 1; if (!l->share[0]) return 0; }
    long r = create(c, tid, l->path, 0x00100080, 1, 0, 0, fid, e);
    if (r < 0) return r;
    if (e->dir) e->size = 0;
    close_fid(c, tid, fid);
    return 0;
}
static long smb_stat(loc_t *l, fent_t *e) { WITH(l, do_stat(c, tid, l, e)) }

static long do_mkdir(conn_t *c, uint32_t tid, loc_t *l)
{
    uint8_t fid[16];
    long e = create(c, tid, l->path, 0x00100080, 2, 1, 0, fid, 0);
    return e < 0 ? e : close_fid(c, tid, fid);
}
static long smb_mkdir(loc_t *l) { if (!l->share[0]) return -EPERM; WITH(l, do_mkdir(c, tid, l)) }

static long do_remove(conn_t *c, uint32_t tid, loc_t *l, int dir)
{
    uint8_t fid[16];
    long e = create(c, tid, l->path, 0x00110080, 1, 0x1000 | (dir ? 1 : 0x40), 0, fid, 0);   /* delete on close */
    return e < 0 ? e : close_fid(c, tid, fid);
}
static long smb_remove(loc_t *l, int dir) { if (!l->share[0] || !l->path[0]) return -EPERM; WITH(l, do_remove(c, tid, l, dir)) }

static long do_rename(conn_t *c, uint32_t tid, loc_t *a, loc_t *b)
{
    uint8_t fid[16];
    long e = create(c, tid, a->path, 0x00110080, 1, 0, 0, fid, 0);
    if (e < 0) return e;
    uint8_t *q = body(c, SET_INFO, tid);
    memset(q, 0, 32 + 20);
    size_t n = smb_path(q + 32 + 20, 1500, b->path);
    put16(q, 33); q[2] = 1; q[3] = 10;                         /* FileRenameInformation */
    put32(q + 4, (uint32_t)(20 + n)); put16(q + 8, 64 + 32); memcpy(q + 16, fid, 16);
    put32(q + 32 + 16, (uint32_t)n);
    size_t rn; long er = 0;
    if (!call(c, 32 + 20 + n, &rn, &er)) return er;
    e = status ? fail(status) : 0;
    close_fid(c, tid, fid);
    return e;
}
static long smb_rename(loc_t *a, loc_t *b)
{
    if (strcmp(a->host, b->host) || strcmp(a->share, b->share) || !a->share[0]) return -EXDEV;
    WITH(a, do_rename(c, tid, a, b))
}

static long do_open(conn_t *c, uint32_t tid, loc_t *l, int write, void **h)
{
    fh_t *f = 0;
    for (int i = 0; i < 4 && !f; i++) if (!fhs[i].c) f = &fhs[i];
    if (!f) return -EMFILE;
    fent_t e;
    long r = write ? create(c, tid, l->path, 0x00100182, 5, 0x40, 0x80, f->fid, &e)    /* write: overwrite or make */
                   : create(c, tid, l->path, 0x00100081, 1, 0x40, 0, f->fid, &e);
    if (r < 0) return r;
    f->c = c; f->tid = tid; f->off = 0; f->size = e.size; f->write = write;
    *h = f;
    return 0;
}
static long smb_open(loc_t *l, int write, void **h) { if (!l->share[0] || !l->path[0]) return -EISDIR; WITH(l, do_open(c, tid, l, write, h)) }

static long smb_read(void *h, void *buf, size_t n)
{
    fh_t *f = h;
    if (!f->c->used) return -EPIPE;
    uint32_t max = f->c->maxread && f->c->maxread < CHUNK ? f->c->maxread : CHUNK;
    if (n > max) n = max;
    uint8_t *b = body(f->c, READ, f->tid);
    memset(b, 0, 49);
    put16(b, 49); b[2] = 0x50; put32(b + 4, (uint32_t)n); put64(b + 8, f->off); memcpy(b + 16, f->fid, 16);
    size_t rn; long e = 0;
    uint8_t *a = call(f->c, 49, &rn, &e);
    if (!a) return e;
    if (status == ST_EOF) return 0;
    if (status) return fail(status);
    size_t dl = get32(a + 4), dof = a[2];
    if (dof < 64 || dof - 64 + dl > rn || dl > n) return -EPROTO;
    memcpy(buf, a + dof - 64, dl);
    f->off += dl;
    return (long)dl;
}
static long smb_write(void *h, const void *buf, size_t n)
{
    fh_t *f = h;
    if (!f->c->used) return -EPIPE;
    uint32_t max = f->c->maxwrite && f->c->maxwrite < CHUNK ? f->c->maxwrite : CHUNK;
    size_t done = 0;
    while (done < n) {
        size_t k = n - done < max ? n - done : max;
        uint8_t *b = body(f->c, WRITE, f->tid);
        memset(b, 0, 48);
        put16(b, 49); put16(b + 2, 64 + 48); put32(b + 4, (uint32_t)k); put64(b + 8, f->off); memcpy(b + 16, f->fid, 16);
        memcpy(b + 48, (const uint8_t *)buf + done, k);
        size_t rn; long e = 0;
        uint8_t *a = call(f->c, 48 + k, &rn, &e);
        if (!a) return e;
        if (status) return fail(status);
        uint32_t w = get32(a + 4);
        if (!w || w > k) return -EIO;
        f->off += w; done += w;
    }
    return (long)n;
}
static long smb_close(void *h, int ok)
{
    fh_t *f = h;
    (void)ok;
    long e = f->c->used ? close_fid(f->c, f->tid, f->fid) : -EPIPE;
    memset(f, 0, sizeof *f);
    return e;
}

const ops_t smb_ops = { smb_list, smb_stat, smb_mkdir, smb_remove, smb_rename, smb_open, smb_read, smb_write, smb_close };
