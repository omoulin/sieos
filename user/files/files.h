/*
 * files.h - What /bin/files' parts share (docs/files.md): places, entries,
 * and the operations each kind of place has (files.c: this computer's
 * files; smb.c: Windows / Samba shares; ftp.c: FTP servers).
 *
 * Part of SIEOS. (c) Olivier Moulin. SPDX-License-Identifier: GPL-3.0-only
 */
#pragma once
#include "net.h"
#include "mk/crypto.h"

typedef struct { char *s; size_t len, cap; } buf_t;
void *memchr(const void *s, int c, size_t n);
int   strncmp(const char *a, const char *b, size_t n);
char *strrchr(const char *s, int c);
char *strstr(const char *h, const char *n);

/* A place: "/home/alice/x", "smb://[DOMAIN;][user@]host[:port]/share/dir/x",
 * "ftp://[user@]host[:port]/dir/x". */
enum { L_LOCAL, L_SMB, L_FTP };
typedef struct {
    int kind;
    char host[128], user[64], domain[64], pass[128];
    uint16_t port;
    char share[96];                     /* SMB: the share; "": the server itself (its shares) */
    char path[768];                     /* local and FTP: from "/"; SMB: under the share, no '/' first */
} loc_t;

typedef struct { char name[256]; int dir; uint64_t size; int64_t mtime; } fent_t;   /* mtime: s since 1970, 0: not known */
typedef int (*each_fn)(const fent_t *e, void *ctx);   /* nonzero: stop there */

typedef struct {
    long (*list)(loc_t *l, each_fn f, void *ctx);      /* a folder's entries ("." and ".." not) */
    long (*stat)(loc_t *l, fent_t *e);                 /* -ENOENT if not there */
    long (*mkdir)(loc_t *l);
    long (*remove)(loc_t *l, int dir);                 /* a file, or an empty folder */
    long (*rename)(loc_t *from, loc_t *to);            /* on the same server */
    long (*open)(loc_t *l, int write, void **h);       /* write: made, or emptied */
    long (*read)(void *h, void *buf, size_t n);        /* -> bytes, 0 at the end */
    long (*write)(void *h, const void *buf, size_t n);
    long (*close)(void *h, int ok);                    /* ok 0: given up (not all written) */
} ops_t;
extern const ops_t local_ops, smb_ops, ftp_ops;

extern char why[200];                   /* a server's own words for the last error ("" if none) */
int  cancelled(void);                   /* Ctrl-C (or the window's Stop) since the command began */
void say_why(const char *fmt, ...);     /* -> why */

/* UTF-8 <-> UTF-16LE (smb.c's names) -> bytes written */
size_t utf16_of(uint8_t *out, size_t cap, const char *s);
size_t utf8_of(char *out, size_t cap, const uint8_t *u, size_t n);
int64_t filetime_s(uint64_t ft);        /* Windows' 100 ns since 1601 -> s since 1970 */
