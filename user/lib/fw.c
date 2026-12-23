/*
 * fw.c - The firewall's rules as text (docs/net.md): one line each, as in
 * /etc/firewall.conf, the command firewall(1) and Settings > Firewall:
 *
 *   allow|block in|out [tcp|udp|any] [PORT | FIRST-LAST] [from|to ADDRESS[/BITS]]
 *
 * e.g. "allow in tcp 22", "allow in udp 5000-5010 from 192.168.1.0/24",
 * "block out any to 10.0.0.0/8". netd keeps the rules (mk/proto.h) and reads
 * and writes the whole file itself.
 *
 * Part of SIEOS. (c) Olivier Moulin. SPDX-License-Identifier: GPL-3.0-only
 */
#include "mk.h"

static const char *dec(const char *s, uint32_t *v, uint32_t max)   /* digits -> past them, 0: none or too big */
{
    uint32_t x = 0; int d = 0;
    while (*s >= '0' && *s <= '9' && d < 6) { x = x * 10 + (uint32_t)(*s++ - '0'); d++; }
    if (!d || x > max) return 0;
    *v = x;
    return s;
}
static char *put(char *p, uint32_t v)
{
    char b[12]; int n = 0;
    do b[n++] = (char)('0' + v % 10); while (v /= 10);
    while (n) *p++ = b[--n];
    return p;
}

int ip_parse(const char *s, uint32_t *ip)
{
    uint32_t v = 0, x;
    for (int k = 0; k < 4; k++) {
        if (!(s = dec(s, &x, 255)) || (k < 3 && *s++ != '.')) return -1;
        v = v << 8 | x;
    }
    if (*s) return -1;
    *ip = v;
    return 0;
}

int fw_word(const char **s, const char *w)               /* the next word is w: past it */
{
    const char *p = *s;
    while (*p == ' ' || *p == '\t') p++;
    size_t n = strlen(w);
    if (memcmp(p, w, n) || (p[n] && p[n] != ' ' && p[n] != '\t')) return 0;
    *s = p + n;
    return 1;
}

int fw_rule_parse(const char *s, net_fwrule_t *r)
{
    memset(r, 0, sizeof *r);
    if (fw_word(&s, "allow")) r->allow = 1; else if (!fw_word(&s, "block")) return -EINVAL;
    if (fw_word(&s, "out")) r->out = 1; else if (!fw_word(&s, "in")) return -EINVAL;
    if (fw_word(&s, "tcp")) r->proto = NET_TCP; else if (fw_word(&s, "udp")) r->proto = NET_UDP; else fw_word(&s, "any");
    while (*s == ' ' || *s == '\t') s++;
    uint32_t a, b;
    if (*s >= '0' && *s <= '9') {
        if (!(s = dec(s, &a, 65535)) || !a) return -EINVAL;
        b = a;
        if (*s == '-' && (!(s = dec(s + 1, &b, 65535)) || b < a)) return -EINVAL;
        if (*s && *s != ' ' && *s != '\t') return -EINVAL;
        r->port = (uint16_t)a; r->port_hi = (uint16_t)b;
    }
    if (fw_word(&s, "from") || fw_word(&s, "to")) {
        char ad[20]; int n = 0;
        while (*s == ' ' || *s == '\t') s++;
        while (*s && *s != '/' && *s != ' ' && *s != '\t' && n < 19) ad[n++] = *s++;
        ad[n] = 0;
        uint32_t bits = 32;
        if (ip_parse(ad, &r->ip) || (*s == '/' && !(s = dec(s + 1, &bits, 32))) || !bits) return -EINVAL;
        r->bits = (uint8_t)bits;
        r->ip &= ~0u << (32 - bits);
    }
    while (*s == ' ' || *s == '\t' || *s == '\r') s++;
    return *s && *s != '#' ? -EINVAL : 0;
}

char *fw_rule_str(const net_fwrule_t *r, char *out)      /* (at most 64 bytes) */
{
    char *p = out;
    p += strlcpy(p, r->allow ? "allow " : "block ", 8);
    p += strlcpy(p, r->out ? "out " : "in ", 8);
    p += strlcpy(p, r->proto == NET_TCP ? "tcp" : r->proto == NET_UDP ? "udp" : "any", 4);
    if (r->port) { *p++ = ' '; p = put(p, r->port); if (r->port_hi > r->port) { *p++ = '-'; p = put(p, r->port_hi); } }
    if (r->bits) {
        p += strlcpy(p, r->out ? " to " : " from ", 8);
        for (int k = 3; k >= 0; k--) { p = put(p, r->ip >> (8 * k) & 255); if (k) *p++ = '.'; }
        if (r->bits < 32) { *p++ = '/'; p = put(p, r->bits); }
    }
    *p = 0;
    return out;
}
