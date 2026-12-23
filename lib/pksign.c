/*
 * pksign.c - pubkey.c with its signing functions too (rsa_sign,
 * ecdsa_sign): a TLS client certificate's signature, which only /bin/vpn
 * makes. It links this object in place of the library's pubkey.o, so the
 * other programs do not carry the code.
 *
 * Part of SIEOS. (c) Olivier Moulin. SPDX-License-Identifier: GPL-3.0-only
 */
#define PUBKEY_SIGN
#include "pubkey.c"
