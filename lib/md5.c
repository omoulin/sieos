/*
 * md5.c - MD5 (RFC 1321), MD4 (RFC 1320) and HMAC-MD5 (RFC 2104): only for
 * SMB's NTLMv2 login (user/files/smb.c: the NT hash is MD4 of the password,
 * the proofs HMAC-MD5). Both hashes are broken for collisions; NTLM uses
 * them as keyed functions, where that does not apply. Nothing else should.
 *
 * Part of SIEOS. (c) Olivier Moulin. SPDX-License-Identifier: GPL-3.0-only
 */
#include "mk/crypto.h"
#include "mk/lib.h"

static uint32_t rol(uint32_t x, int n) { return x << n | x >> (32 - n); }
static uint32_t le32(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }

static void md5_block(uint32_t h[4], const uint8_t *p)
{
    static const uint32_t K[64] = {
        0xd76aa478, 0xe8c7b756, 0x242070db, 0xc1bdceee, 0xf57c0faf, 0x4787c62a, 0xa8304613, 0xfd469501,
        0x698098d8, 0x8b44f7af, 0xffff5bb1, 0x895cd7be, 0x6b901122, 0xfd987193, 0xa679438e, 0x49b40821,
        0xf61e2562, 0xc040b340, 0x265e5a51, 0xe9b6c7aa, 0xd62f105d, 0x02441453, 0xd8a1e681, 0xe7d3fbc8,
        0x21e1cde6, 0xc33707d6, 0xf4d50d87, 0x455a14ed, 0xa9e3e905, 0xfcefa3f8, 0x676f02d9, 0x8d2a4c8a,
        0xfffa3942, 0x8771f681, 0x6d9d6122, 0xfde5380c, 0xa4beea44, 0x4bdecfa9, 0xf6bb4b60, 0xbebfbc70,
        0x289b7ec6, 0xeaa127fa, 0xd4ef3085, 0x04881d05, 0xd9d4d039, 0xe6db99e5, 0x1fa27cf8, 0xc4ac5665,
        0xf4292244, 0x432aff97, 0xab9423a7, 0xfc93a039, 0x655b59c3, 0x8f0ccc92, 0xffeff47d, 0x85845dd1,
        0x6fa87e4f, 0xfe2ce6e0, 0xa3014314, 0x4e0811a1, 0xf7537e82, 0xbd3af235, 0x2ad7d2bb, 0xeb86d391 };
    static const uint8_t R[16] = { 7, 12, 17, 22, 5, 9, 14, 20, 4, 11, 16, 23, 6, 10, 15, 21 };
    uint32_t w[16], a = h[0], b = h[1], c = h[2], d = h[3];
    for (int i = 0; i < 16; i++) w[i] = le32(p + 4 * i);
    for (int i = 0; i < 64; i++) {
        uint32_t f; int g, r = i >> 4;
        if (r == 0) { f = (b & c) | (~b & d); g = i; }
        else if (r == 1) { f = (d & b) | (~d & c); g = (5 * i + 1) & 15; }
        else if (r == 2) { f = b ^ c ^ d; g = (3 * i + 5) & 15; }
        else { f = c ^ (b | ~d); g = (7 * i) & 15; }
        uint32_t t = d; d = c; c = b;
        b += rol(a + f + K[i] + w[g], R[r * 4 + (i & 3)]);
        a = t;
    }
    h[0] += a; h[1] += b; h[2] += c; h[3] += d;
}

static void md4_block(uint32_t h[4], const uint8_t *p)
{
    static const uint8_t o2[16] = { 0, 4, 8, 12, 1, 5, 9, 13, 2, 6, 10, 14, 3, 7, 11, 15 };
    static const uint8_t o3[16] = { 0, 8, 4, 12, 2, 10, 6, 14, 1, 9, 5, 13, 3, 11, 7, 15 };
    static const uint8_t s[12] = { 3, 7, 11, 19, 3, 5, 9, 13, 3, 9, 11, 15 };
    uint32_t w[16], v[4] = { h[0], h[1], h[2], h[3] };
    for (int i = 0; i < 16; i++) w[i] = le32(p + 4 * i);
    for (int i = 0; i < 48; i++) {
        int r = i >> 4, k = i & 15;
        uint32_t *a = &v[(64 - k) & 3], b = v[(65 - k) & 3], c = v[(66 - k) & 3], d = v[(67 - k) & 3], f;
        if (r == 0) f = ((b & c) | (~b & d)) + w[k];
        else if (r == 1) f = ((b & c) | (b & d) | (c & d)) + w[o2[k]] + 0x5a827999;
        else f = (b ^ c ^ d) + w[o3[k]] + 0x6ed9eba1;
        *a = rol(*a + f, s[r * 4 + (k & 3)]);
    }
    for (int i = 0; i < 4; i++) h[i] += v[i];
}

void md5_init(md5_t *m, int md4)
{
    m->h[0] = 0x67452301; m->h[1] = 0xefcdab89; m->h[2] = 0x98badcfe; m->h[3] = 0x10325476;
    m->fill = 0; m->total = 0; m->md4 = md4;
}
void md5_update(md5_t *m, const void *in, size_t n)
{
    const uint8_t *p = in;
    m->total += n;
    while (n) {
        size_t k = 64 - m->fill < n ? 64 - m->fill : n;
        memcpy(m->buf + m->fill, p, k);
        m->fill += k; p += k; n -= k;
        if (m->fill == 64) { (m->md4 ? md4_block : md5_block)(m->h, m->buf); m->fill = 0; }
    }
}
void md5_final(md5_t *m, uint8_t out[16])
{
    uint64_t bits = m->total * 8;
    uint8_t pad[72] = { 0x80 };
    size_t k = (m->fill < 56 ? 56 : 120) - m->fill;
    for (int i = 0; i < 8; i++) pad[k + i] = (uint8_t)(bits >> (8 * i));
    md5_update(m, pad, k + 8);
    for (int i = 0; i < 16; i++) out[i] = (uint8_t)(m->h[i / 4] >> (8 * (i & 3)));
}
void md5(uint8_t out[16], const void *in, size_t n) { md5_t m; md5_init(&m, 0); md5_update(&m, in, n); md5_final(&m, out); }
void md4(uint8_t out[16], const void *in, size_t n) { md5_t m; md5_init(&m, 1); md5_update(&m, in, n); md5_final(&m, out); }

/* HMAC-MD5 (RFC 2104). */
void hmac_md5(uint8_t out[16], const void *key, size_t klen, const void *in, size_t n)
{
    uint8_t k[64] = { 0 }, ip[64], op[64], ih[16];
    if (klen > 64) md5(k, key, klen); else memcpy(k, key, klen);
    for (int i = 0; i < 64; i++) { ip[i] = k[i] ^ 0x36; op[i] = k[i] ^ 0x5c; }
    md5_t m;
    md5_init(&m, 0); md5_update(&m, ip, 64); md5_update(&m, in, n); md5_final(&m, ih);
    md5_init(&m, 0); md5_update(&m, op, 64); md5_update(&m, ih, 16); md5_final(&m, out);
    wipe(k, sizeof k); wipe(ip, sizeof ip); wipe(op, sizeof op);
}
