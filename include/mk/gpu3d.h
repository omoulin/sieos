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
 *   G3_LEND    w[1] = resource, w[2] = pid: that program may show it in its window
 *              too (a browser whose pages are drawn by another process) -> 0
 *
 * The desktop (root only) may have the card's screen, and other programs'
 * textures on it without their pixels ever leaving the card:
 *
 *   G3_SCREEN  w[1] = width | height << 16: the screen is the caller's, black, at
 *              that size (0: given back; a card that is a VGA too shows that again) -> 0
 *   G3_SHOW    sbuf = g3_show_t, then (flag G3_PIXELS) the picture's pixels in its
 *              box, row after row, uint32_t 0xAARRGGBB: the box of the screen is
 *              worked out again, its windows from the first to the last, then the
 *              picture over them (its colours times their A already; A 0: the
 *              window shows), and shown (but with G3_MORE: with the next one) -> 0
 *   G3_SMALL   w[1] = resource, w[2] = its program's pid, w[3] = width | height << 16
 *              (at most 64 each) | 1 << 32 if its first row is the top one: it, shrunk;
 *              rbuf <- its pixels -> their size
 *
 * At most G3_MAX bytes of pixels or commands a message. Errors: -ENOENT (no
 * such card), -EBADF (not the caller's resource), -EIO (the card refused).
 *
 * Part of SIEOS. (c) Olivier Moulin. SPDX-License-Identifier: GPL-3.0-only
 */
#pragma once
#include <stdint.h>

enum { G3_CAPS = 1, G3_CREATE, G3_UNREF, G3_PUT, G3_GET, G3_SUBMIT, G3_SCREEN, G3_SHOW, G3_SMALL, G3_LEND };
#define G3_MAX (8u << 20)
#define G3_HEAD(level, stride) ((uint64_t)(level) << 32 | (uint32_t)(stride))
#define G3_BOX 24                        /* the box's bytes, before the pixels */
#define G3_WINS 8
enum { G3_PIXELS = 1, G3_MORE = 2 };
typedef struct {
    int32_t x0, y0, x1, y1;              /* the box */
    uint32_t flags, nwin;
    struct { uint32_t res; int32_t pid; int32_t x0, y0, x1, y1, w, h; } win[G3_WINS];   /* a program's texture (w x h,
                                            its first row the lowest, as OpenGL's; h negative: the top one) and where it goes */
} g3_show_t;
