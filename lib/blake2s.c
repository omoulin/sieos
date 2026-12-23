/*
 * blake2s.c - BLAKE2s (RFC 7693): BLAKE2b's 32-bit sibling, a 64-byte
 * block mixed into an 8-word state by 10 rounds; and HMAC over it (RFC
 * 2104, 64-byte blocks). WireGuard's hash, MAC and key derivation
 * (user/vpn/wg.c).
 *
 * Part of SIEOS. (c) Olivier Moulin. SPDX-License-Identifier: GPL-3.0-only
 */
#include "mk/crypto.h"
#include "mk/lib.h"

static const uint32_t IV[8] = {
    0x6A09E667, 0xBB67AE85, 0x3C6EF372, 0xA54FF53A, 0x510E527F, 0x9B05688C, 0x1F83D9AB, 0x5BE0CD19,
};
static const uint8_t SIGMA[10][16] = {
    { 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15 }, { 14, 10, 4, 8, 9, 15, 13, 6, 1, 12, 0, 2, 11, 7, 5, 3 },
    { 11, 8, 12, 0, 5, 2, 15, 13, 10, 14, 3, 6, 7, 1, 9, 4 }, { 7, 9, 3, 1, 13, 12, 11, 14, 2, 6, 5, 10, 4, 0, 15, 8 },
    { 9, 0, 5, 7, 2, 4, 10, 15, 14, 1, 11, 12, 6, 8, 3, 13 }, { 2, 12, 6, 10, 0, 11, 8, 3, 4, 13, 7, 5, 15, 14, 1, 9 },
    { 12, 5, 1, 15, 14, 13, 4, 10, 0, 7, 6, 3, 9, 2, 8, 11 }, { 13, 11, 7, 14, 12, 1, 3, 9, 5, 0, 15, 4, 8, 6, 2, 10 },
    { 6, 15, 14, 9, 11, 3, 0, 8, 12, 2, 13, 7, 1, 4, 10, 5 }, { 10, 2, 8, 4, 7, 6, 1, 5, 15, 11, 9, 14, 3, 12, 13, 0 },
};
#define ROTR(x, n) ((x) >> (n) | (x) << (32 - (n)))
#define G(a, b, c, d, x, y) do { a += b + x; d = ROTR(d ^ a, 16); c += d; b = ROTR(b ^ c, 12); \
                                 a += b + y; d = ROTR(d ^ a, 8); c += d; b = ROTR(b ^ c, 7); } while (0)

static void compress(blake2s_t *s, int last)
{
    uint32_t v[16], m[16];
    for (int i = 0; i < 16; i++)
        m[i] = s->b[4 * i] | s->b[4 * i + 1] << 8 | s->b[4 * i + 2] << 16 | (uint32_t)s->b[4 * i + 3] << 24;
    for (int i = 0; i < 8; i++) { v[i] = s->h[i]; v[i + 8] = IV[i]; }
    v[12] ^= (uint32_t)s->t; v[13] ^= (uint32_t)(s->t >> 32);
    if (last) v[14] = ~v[14];
    for (int r = 0; r < 10; r++) {
        const uint8_t *z = SIGMA[r];
        G(v[0], v[4], v[8],  v[12], m[z[0]],  m[z[1]]);
        G(v[1], v[5], v[9],  v[13], m[z[2]],  m[z[3]]);
        G(v[2], v[6], v[10], v[14], m[z[4]],  m[z[5]]);
        G(v[3], v[7], v[11], v[15], m[z[6]],  m[z[7]]);
        G(v[0], v[5], v[10], v[15], m[z[8]],  m[z[9]]);
        G(v[1], v[6], v[11], v[12], m[z[10]], m[z[11]]);
        G(v[2], v[7], v[8],  v[13], m[z[12]], m[z[13]]);
        G(v[3], v[4], v[9],  v[14], m[z[14]], m[z[15]]);
    }
    for (int i = 0; i < 8; i++) s->h[i] ^= v[i] ^ v[i + 8];
}

void blake2s_init(blake2s_t *s, size_t outlen, const void *key, size_t keylen)
{
    memcpy(s->h, IV, sizeof IV);
    s->h[0] ^= 0x01010000 ^ (uint32_t)keylen << 8 ^ (uint32_t)outlen;
    s->t = s->c = 0;
    s->outlen = outlen;
    if (keylen) {
        memset(s->b, 0, sizeof s->b);
        memcpy(s->b, key, keylen);
        s->c = 64;
    }
}

void blake2s_update(blake2s_t *s, const void *in, size_t n)
{
    const uint8_t *p = in;
    while (n) {
        if (s->c == 64) { s->t += 64; compress(s, 0); s->c = 0; }
        size_t k = 64 - s->c < n ? 64 - s->c : n;
        memcpy(s->b + s->c, p, k);
        s->c += k; p += k; n -= k;
    }
}

void blake2s_final(blake2s_t *s, void *out)
{
    uint8_t h[32];
    s->t += s->c;
    memset(s->b + s->c, 0, 64 - s->c);
    compress(s, 1);
    for (int i = 0; i < 8; i++) { h[4 * i] = (uint8_t)s->h[i]; h[4 * i + 1] = (uint8_t)(s->h[i] >> 8);
                                  h[4 * i + 2] = (uint8_t)(s->h[i] >> 16); h[4 * i + 3] = (uint8_t)(s->h[i] >> 24); }
    memcpy(out, h, s->outlen);
    wipe(s, sizeof *s);
}

void blake2s(void *out, size_t outlen, const void *key, size_t keylen, const void *in, size_t n)
{
    blake2s_t s;
    blake2s_init(&s, outlen, key, keylen);
    blake2s_update(&s, in, n);
    blake2s_final(&s, out);
}

void hmac_blake2s(uint8_t out[32], const void *key, size_t klen, const void *in, size_t n)
{
    uint8_t k[64] = { 0 }, pad[64], ih[32];
    if (klen > 64) blake2s(k, 32, 0, 0, key, klen); else memcpy(k, key, klen);
    blake2s_t s;
    for (int i = 0; i < 64; i++) pad[i] = k[i] ^ 0x36;
    blake2s_init(&s, 32, 0, 0); blake2s_update(&s, pad, 64); blake2s_update(&s, in, n); blake2s_final(&s, ih);
    for (int i = 0; i < 64; i++) pad[i] = k[i] ^ 0x5c;
    blake2s_init(&s, 32, 0, 0); blake2s_update(&s, pad, 64); blake2s_update(&s, ih, 32); blake2s_final(&s, out);
    wipe(k, sizeof k); wipe(pad, sizeof pad); wipe(ih, sizeof ih);
}
