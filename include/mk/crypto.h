/*
 * mk/crypto.h - The cryptographic building blocks, written for SIEOS from
 * their public specifications and checked against their official test
 * vectors (tests/crypto):
 *   BLAKE2b   (RFC 7693) a fast hash, also the base of Argon2;
 *   ChaCha20  (RFC 8439) the stream cipher behind the kernel's random numbers;
 *   Argon2    (RFC 9106) password hashing that needs a lot of memory, so that
 *             guessing passwords with many machines in parallel is expensive.
 * All are plain 64-bit integer code: no floating point, no vector registers.
 *
 * Part of SIEOS. (c) Olivier Moulin. SPDX-License-Identifier: GPL-3.0-only
 */
#pragma once
#include <stdint.h>
#include <stddef.h>

/* ---- BLAKE2b: digests of 1 to 64 bytes, optionally keyed (a MAC). */
typedef struct { uint64_t h[8], t; uint8_t b[128]; size_t c, outlen; } blake2b_t;
void blake2b_init(blake2b_t *s, size_t outlen, const void *key, size_t keylen);
void blake2b_update(blake2b_t *s, const void *in, size_t n);
void blake2b_final(blake2b_t *s, void *out);
void blake2b(void *out, size_t outlen, const void *in, size_t n);

/* ---- BLAKE2s (32-bit words, 64-byte blocks): digests of 1 to 32 bytes,
 * optionally keyed; HMAC over BLAKE2s-256 (WireGuard). */
typedef struct { uint32_t h[8]; uint64_t t; uint8_t b[64]; size_t c, outlen; } blake2s_t;
void blake2s_init(blake2s_t *s, size_t outlen, const void *key, size_t keylen);
void blake2s_update(blake2s_t *s, const void *in, size_t n);
void blake2s_final(blake2s_t *s, void *out);
void blake2s(void *out, size_t outlen, const void *key, size_t keylen, const void *in, size_t n);
void hmac_blake2s(uint8_t out[32], const void *key, size_t klen, const void *in, size_t n);

/* ---- ChaCha20: one 64-byte block of keystream for (key, counter, nonce). */
void chacha20_block(const uint32_t key[8], uint32_t counter, const uint32_t nonce[3], uint8_t out[64]);

/* ---- Argon2. mem must hold m_kib KiB (8-byte aligned); the caller owns it
 * (and should wipe and free it right after: it holds password-derived data).
 * Returns 0, or -1 for parameters out of range. */
enum { ARGON2_D = 0, ARGON2_I = 1, ARGON2_ID = 2 };
typedef struct {
    const void *pwd, *salt, *secret, *ad;       /* secret and ad may be 0 */
    uint32_t pwdlen, saltlen, secretlen, adlen;
    uint32_t t, m_kib, p, type;                 /* passes, memory in KiB, lanes, ARGON2_* */
} argon2_t;
int argon2(const argon2_t *a, void *out, uint32_t outlen, void *mem);

/* Compare two secrets in time that does not depend on where they differ;
 * erase a secret (the compiler may not skip it). */
int  ct_equal(const void *a, const void *b, size_t n);
void wipe(void *p, size_t n);

/* ---- For TLS 1.3 and 1.2 (user/lib/tls.c): hashes, MACs, key derivation,
 * authenticated encryption, key exchange and signature checks. */

/* SHA-2 (FIPS 180-4): SHA256 (32-byte digest), SHA384 (48), SHA512 (64). */
enum { SHA256 = 1, SHA384, SHA512 };
typedef struct {
    uint32_t h32[8]; uint64_t h64[8];
    uint8_t buf[128]; size_t fill, bs, len; uint64_t total; int alg;
} sha_t;
void   sha_init(sha_t *s, int alg);
void   sha_update(sha_t *s, const void *in, size_t n);
void   sha_final(sha_t *s, void *out);
void   sha(int alg, void *out, const void *in, size_t n);
size_t sha_len(int alg);
/* SHA-1 (FIPS 180-4, sha1.c): only for git's object names and checksums. */
typedef struct { uint32_t h[5]; uint8_t buf[64]; size_t fill; uint64_t total; } sha1_t;
void sha1_init(sha1_t *s);
void sha1_update(sha1_t *s, const void *in, size_t n);
void sha1_final(sha1_t *s, uint8_t out[20]);
void sha1(uint8_t out[20], const void *in, size_t n);
/* HMAC-SHA-1 and PBKDF2-HMAC-SHA-1 (RFC 2104, 8018; sha1.c): WPA2's
 * passphrase to key (4096 rounds) and its handshake MICs. */
void hmac_sha1(uint8_t out[20], const void *key, size_t klen, const void *in, size_t n);
void pbkdf2_sha1(uint8_t *out, size_t olen, const void *pw, size_t plen, const void *salt, size_t slen, int rounds);
/* MD5 and MD4 (md5.c), and HMAC-MD5: only for SMB's NTLMv2 login (the NT
 * hash is MD4, its proofs HMAC-MD5). Broken hashes: nothing else uses them. */
typedef struct { uint32_t h[4]; uint8_t buf[64]; size_t fill; uint64_t total; int md4; } md5_t;
void md5_init(md5_t *m, int md4);
void md5_update(md5_t *m, const void *in, size_t n);
void md5_final(md5_t *m, uint8_t out[16]);
void md5(uint8_t out[16], const void *in, size_t n);
void md4(uint8_t out[16], const void *in, size_t n);
void hmac_md5(uint8_t out[16], const void *key, size_t klen, const void *in, size_t n);
/* HMAC (RFC 2104) and HKDF (RFC 5869) over those hashes. */
typedef struct { sha_t inner, outer; } hmac_t;
void hmac_init(hmac_t *h, int alg, const void *key, size_t klen);
void hmac_update(hmac_t *h, const void *in, size_t n);
void hmac_final(hmac_t *h, void *out);
void hmac(int alg, void *out, const void *key, size_t klen, const void *in, size_t n);
void hkdf_extract(int alg, void *prk, const void *salt, size_t slen, const void *ikm, size_t ilen);
void hkdf_expand(int alg, void *out, size_t olen, const void *prk, size_t plen, const void *info, size_t ilen);

/* Authenticated encryption with a 12-byte nonce and a 16-byte tag:
 * ChaCha20-Poly1305 (RFC 8439), AES-128-GCM or AES-256-GCM (NIST SP 800-38D).
 * seal: out = ciphertext (n bytes) + tag; open: in = ciphertext + tag
 * (n bytes in all), out = n - 16 bytes; -1 if the tag is wrong (out wiped). */
enum { AEAD_CHACHA20_POLY1305 = 1, AEAD_AES128_GCM, AEAD_AES256_GCM };
typedef struct { int alg, nr; uint8_t key[32]; uint32_t rk[60]; uint64_t hh, hl; } aead_t;
void aead_init(aead_t *a, int alg, const uint8_t *key);
void aead_seal(const aead_t *a, const uint8_t nonce[12], const void *ad, size_t adlen,
               const void *in, size_t n, uint8_t *out);
int  aead_open(const aead_t *a, const uint8_t nonce[12], const void *ad, size_t adlen,
               const void *in, size_t n, uint8_t *out);
/* The AES block cipher alone (FIPS 197): the round keys of a 4- or 8-word
 * key (nk), then one 16-byte block (nr = 6 + nk rounds). */
void aes_expand(uint32_t rk[60], const uint8_t *key, int nk);
void aes_encrypt(const uint32_t *rk, int nr, const uint8_t in[16], uint8_t out[16]);

/* AES key unwrap (RFC 3394): n bytes of in (8 more than the key data)
 * into out (n - 8); kek of 16 or 32 bytes. -1 if the integrity check fails. */
int aes_unwrap(const uint8_t *kek, size_t klen, const uint8_t *in, size_t n, uint8_t *out);

/* The pieces of ChaCha20-Poly1305 on their own, for SSH's variant
 * (chacha20-poly1305@openssh.com: user/lib/ssh.c): the keystream from block
 * `ctr` xor-ed into n bytes (in may be out), and a Poly1305 tag. */
void chacha20_xor(const uint8_t key[32], const uint8_t nonce[12], uint32_t ctr,
                  const uint8_t *in, uint8_t *out, size_t n);
void poly1305(uint8_t tag[16], const uint8_t key[32], const void *m, size_t n);

/* X25519 (RFC 7748): out = scalar * point (32-byte little-endian values);
 * x25519_base: scalar * the standard base point. -1 if the result is all
 * zeros (a malicious peer's point). */
int x25519(uint8_t out[32], const uint8_t scalar[32], const uint8_t point[32]);
int x25519_base(uint8_t out[32], const uint8_t scalar[32]);

/* Ed25519 signatures (RFC 8032), for SSH: seed = the 32-byte secret key.
 * verify: 0 if valid, -1 if not. */
void ed25519_public(uint8_t pub[32], const uint8_t seed[32]);
void ed25519_sign(uint8_t sig[64], const void *m, size_t n, const uint8_t seed[32], const uint8_t pub[32]);
int  ed25519_verify(const uint8_t sig[64], const void *m, size_t n, const uint8_t pub[32]);

/* Elliptic curves P-256 and P-384 (FIPS 186): ECDSA signature checks
 * (for certificates and TLS), and key exchange (ECDH; L = 32 or 48 bytes:
 * priv L random bytes, pub 2L + 1, the shared secret L). Points are
 * "uncompressed": 04 || x || y. Return 0 if valid, -1 if not. */
enum { P256 = 1, P384 };
int ecdsa_verify(int curve, const uint8_t *pub, size_t publen, const uint8_t *hash, size_t hlen,
                 const uint8_t *r, size_t rlen, const uint8_t *s, size_t slen);
int ec_public(int curve, uint8_t *pub, const uint8_t *priv);
int ec_shared(int curve, uint8_t *out, const uint8_t *priv, const uint8_t *peer, size_t plen);

/* RSA signature checks (RFC 8017): PKCS #1 v1.5 and PSS (MGF1 with the same
 * hash, salt as long as the hash), moduli up to 4096 bits. 0 if valid. */
int rsa_verify_pkcs1(const uint8_t *n, size_t nlen, const uint8_t *e, size_t elen,
                     int alg, const uint8_t *hash, const uint8_t *sig, size_t slen);
int rsa_verify_pss(const uint8_t *n, size_t nlen, const uint8_t *e, size_t elen,
                   int alg, const uint8_t *hash, const uint8_t *sig, size_t slen);
/* Signing (a TLS client certificate, user/vpn): RSA with the private
 * exponent d, PKCS #1 v1.5 or PSS (salt: as long as the hash), sig as long
 * as n; ECDSA with the random k (never twice), r and s L bytes each. */
int rsa_sign(const uint8_t *n, size_t nlen, const uint8_t *d, size_t dlen, int alg, const uint8_t *hash,
             int pss, const uint8_t *salt, uint8_t *sig);
int ecdsa_sign(int curve, const uint8_t *priv, const uint8_t *k, const uint8_t *hash, size_t hlen,
               uint8_t *r, uint8_t *s);

/* ---- Bluetooth pairing (btcrypt.c; Core spec Vol 3 Part H 2.2): the
 * functions the host computes, every value little-endian as SMP sends it.
 * LE Secure Connections: f4 (confirm values), f5 (MacKey and LTK), f6
 * (DHKey checks), g2 (the 6-digit number to compare) on AES-CMAC; legacy
 * pairing: c1 (confirm) and s1 (STK) on AES-128; the P-256 key exchange
 * (public keys: X then Y, 32 bytes each). The p256 calls return 0, or -1
 * for a point off the curve. */
void bt_cmac(uint8_t mac[16], const uint8_t key[16], const uint8_t *m, int n);
void bt_f4(uint8_t out[16], const uint8_t u[32], const uint8_t v[32], const uint8_t x[16], uint8_t z);
void bt_f5(uint8_t mackey[16], uint8_t ltk[16], const uint8_t w[32], const uint8_t n1[16], const uint8_t n2[16],
           const uint8_t a1[7], const uint8_t a2[7]);
void bt_f6(uint8_t out[16], const uint8_t w[16], const uint8_t n1[16], const uint8_t n2[16], const uint8_t r[16],
           const uint8_t io[3], const uint8_t a1[7], const uint8_t a2[7]);
uint32_t bt_g2(const uint8_t u[32], const uint8_t v[32], const uint8_t x[16], const uint8_t y[16]);
void bt_c1(uint8_t out[16], const uint8_t k[16], const uint8_t r[16], const uint8_t preq[7], const uint8_t pres[7],
           uint8_t iat, const uint8_t ia[6], uint8_t rat, const uint8_t ra[6]);
void bt_s1(uint8_t out[16], const uint8_t k[16], const uint8_t r1[16], const uint8_t r2[16]);
int  bt_p256_public(uint8_t pub[64], const uint8_t priv[32]);
int  bt_p256_dh(uint8_t dh[32], const uint8_t priv[32], const uint8_t peer[64]);
