/*
 * tlsfull.c - tls.c with what only /bin/vpn needs (TLS_FULL): records
 * carried by the caller (OpenVPN's control channel) and a client
 * certificate. It links this object in place of the library's tls.o, so
 * the other programs do not carry the code.
 *
 * Part of SIEOS. (c) Olivier Moulin. SPDX-License-Identifier: GPL-3.0-only
 */
#define TLS_FULL
#include "tls.c"
