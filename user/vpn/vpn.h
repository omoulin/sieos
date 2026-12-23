/*
 * vpn.h - /bin/vpn: a VPN client, WireGuard (wg.c) and OpenVPN (ovpn.c),
 * holding netd's tunnel (NET_TUN, docs/vpn.md).
 *
 * Part of SIEOS. (c) Olivier Moulin. SPDX-License-Identifier: GPL-3.0-only
 */
#pragma once
#include "mk.h"
#include "net.h"
#include "mk/crypto.h"

#define VPN_DIR  "/etc/vpn"
#define VPN_FATAL (-4000)                      /* a run's end not worth trying again (state says why) */

/* A connection, from its file in /etc/vpn: NAME.conf (WireGuard) or NAME.ovpn. */
typedef struct {
    char name[32];
    int kind;                                  /* NET_TUN_WG or NET_TUN_OVPN */
    char host[8][128]; uint16_t port[8]; uint8_t tcp[8]; int nremote;   /* the servers, in order */
    uint32_t addr, mask, dns[2];               /* WireGuard: from the file; OpenVPN: pushed */
    uint32_t route[16][2]; int nroutes;
    int mtu;
    /* WireGuard */
    uint8_t priv[32], peer[32], psk[32];
    int keepalive;                             /* seconds, 0: none */
    /* OpenVPN */
    uint8_t *ca, *cert, *key;                  /* DER: the CA's certificates, ours (chain), our key */
    size_t calen, certlen, keylen;
    uint8_t ta[256]; int tamode, tadir, taalg; /* tls-auth (1) or tls-crypt (2): the static key */
    int auth_user;                             /* auth-user-pass: a user and password asked for */
    char user[128], pass[128];
    int nopull, redirect;                      /* redirect & 2: remote-cert-tls server */
    char x509name[64]; int x509type;           /* verify-x509-name: the CN (1), or its start (2) */
} conf_t;

int strncmp(const char *a, const char *b, size_t n);
void *memchr(const void *s, int c, size_t n);
char *strrchr(const char *s, int c);
char *strstr(const char *h, const char *n);
char *strdup(const char *s);

extern int fg;                                 /* in the foreground: what it does, on the terminal */
extern net_tun_t tun;                          /* what netd shows (vpn status, Settings) */
void say(const char *fmt, ...);                /* foreground: one line on the terminal */
void state(const char *fmt, ...);              /* tun.state, given to netd */
long tun_set(void);
/* Gives netd what was put (tun_put, tun_sendto), then waits for packets
 * going into the tunnel (cb->into), datagrams on sock (cb->dgram: UDP), or
 * sock readable (*ready: NET_IN...), or ms -> bytes, or -ESHUTDOWN (down). */
typedef struct {
    void (*into)(const uint8_t *p, size_t n);
    void (*dgram)(uint32_t ip, uint16_t port, const uint8_t *d, size_t n);
} tun_cb_t;
long tun_wait(long sock, unsigned ms, const tun_cb_t *cb, int *ready);
void tun_put(const uint8_t *p, size_t n);      /* a packet out of the tunnel */
void tun_sendto(long sock, uint32_t ip, uint16_t port, const void *d, size_t n);   /* a datagram */
void tun_flush(void);                          /* (now) */
int64_t ms_now(void);
uint32_t le32(const uint8_t *p);
void ple32(uint8_t *p, uint32_t v);
uint32_t be32(const uint8_t *p);
void pbe32(uint8_t *p, uint32_t v);
int b64(uint8_t *out, size_t cap, const char *in, size_t n);      /* -> bytes, or -1 */
int vip(const char *s, uint32_t *ip, int *bits);              /* "a.b.c.d[/n]" -> 0 */
uint32_t mask_of(int bits);
int allowed_src(uint32_t src);                 /* a packet out of the tunnel may come from there */
long resolve(conf_t *c, int i, uint32_t *ip);

int  wg_parse(conf_t *c, char *text, const char **why);
long wg_run(conf_t *c);
int  ovpn_parse(conf_t *c, char *text, const char **why);
long ovpn_run(conf_t *c);
