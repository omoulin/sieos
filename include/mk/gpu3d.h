/*
 * mk/gpu3d.h - The 3D card's server (port "gpu3d": user/vgpu, docs/gl.md):
 * what Mesa's virgl driver asks of it (user/gl/virgl_sieos.c). A program
 * gets a context of its own with its first G3_CREATE or G3_SUBMIT; it is
 * ended, with its resources, once the program is gone.
 *
 *   G3_CAPS    rbuf <- what the card can do (virgl's capability set 2, else 1) -> its size
 *   G3_CREATE  sbuf = uint32_t[10]: target, format, bind, width, height, depth,
 *              array size, last level, samples, flags -> the resource's number (> 0)
 *   G3_UNREF   w[1] = resource -> 0
 *   G3_PUT     w[1] = resource, w[2] = G3_HEAD(...), w[3] = layer stride,
 *              sbuf = uint32_t[6] (x, y, z, width, height, depth) then the pixels -> 0
 *   G3_GET     the same, sbuf = uint32_t[7]: how many bytes, the box; rbuf <- the
 *              pixels -> their size
 *   G3_SUBMIT  sbuf = virgl commands (32-bit words) -> 0 once the card has read them
 *
 * At most G3_MAX bytes of pixels or commands a message. Errors: -ENOENT (no
 * such card), -EBADF (not the caller's resource), -EIO (the card refused).
 *
 * Part of SIEOS. (c) Olivier Moulin. SPDX-License-Identifier: GPL-3.0-only
 */
#pragma once
#include <stdint.h>

enum { G3_CAPS = 1, G3_CREATE, G3_UNREF, G3_PUT, G3_GET, G3_SUBMIT };
#define G3_MAX (8u << 20)
#define G3_HEAD(level, stride) ((uint64_t)(level) << 32 | (uint32_t)(stride))
#define G3_BOX 24                        /* the box's bytes, before the pixels */
