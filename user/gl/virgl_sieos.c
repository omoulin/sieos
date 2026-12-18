/*
 * virgl_sieos.c - Mesa's virgl driver on SIEOS's 3D card server (port
 * "gpu3d", mk/gpu3d.h, docs/gl.md): these functions take the place of
 * Mesa's virgl_vtest_socket.c, which asks the same of a test server on
 * Linux through a socket (its protocol 0: no shared memory, the pixels
 * travel with the request). The card takes its commands in order and a
 * G3_GET waits for what was drawn before, so nothing is ever "busy".
 *
 * Part of SIEOS. (c) Olivier Moulin. SPDX-License-Identifier: GPL-3.0-only
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sieos/sieos.h>
#include <mk/gpu3d.h>
#include "util/format/u_format.h"
#include "virgl_vtest_winsys.h"
#include "virgl_vtest_public.h"

/* The card's number for a texture (sieos_gl_texture, mesa.patch). */
uint32_t virgl_sieos_number(struct virgl_hw_res *r);
uint32_t virgl_sieos_number(struct virgl_hw_res *r) { return r->res_handle; }

/* The transfer whose pixels come with the next call (Mesa sends in two steps). */
static __thread struct { uint32_t res, level, stride, layer_stride; struct pipe_box box; } cur;

static long call(uint64_t op, uint64_t a, uint64_t b, uint64_t c, const void *s, size_t sn, void *r, size_t rn)
{
   sieos_msg_t m = { .w = { op, a, b, c }, .sbuf = s, .slen = sn, .rbuf = r, .rlen = rn };
   return sieos_call("gpu3d", &m);
}

static void failed(const char *what, long e)
{
   static int said;
   if (said++ < 5) fprintf(stderr, "virgl: %s: error %ld\n", what, -e);
}

int virgl_vtest_connect(struct virgl_vtest_winsys *vws)
{
   vws->sock_fd = -1;
   vws->protocol_version = 0;
   return 0;
}

int virgl_vtest_send_get_caps(struct virgl_vtest_winsys *vws, struct virgl_drm_caps *caps)
{
   static uint8_t b[4096];
   long n = call(G3_CAPS, 0, 0, 0, 0, 0, b, sizeof b);
   if (n < 0) { failed("the card's abilities", n); return (int)n; }
   memcpy(&caps->caps, b, (size_t)n < sizeof caps->caps ? (size_t)n : sizeof caps->caps);
   return 0;
}

uint32_t virgl_vtest_send_resource_create(struct virgl_vtest_winsys *vws, uint32_t handle, enum pipe_texture_target target,
                                          uint32_t format, uint32_t bind, uint32_t width, uint32_t height, uint32_t depth,
                                          uint32_t array_size, uint32_t last_level, uint32_t nr_samples, uint32_t size, int *out_fd)
{
   uint32_t a[10] = { target, format, bind, width, height, depth, array_size, last_level, nr_samples, 0 };
   long r = call(G3_CREATE, 0, 0, 0, a, sizeof a, 0, 0);
   if (r <= 0) { failed("a texture or buffer", r); return 0; }
   return (uint32_t)r;
}

int virgl_vtest_send_resource_unref(struct virgl_vtest_winsys *vws, uint32_t handle)
{
   return (int)call(G3_UNREF, handle, 0, 0, 0, 0, 0, 0);
}

int virgl_vtest_submit_cmd(struct virgl_vtest_winsys *vws, uint32_t *buf, uint32_t buf_len)
{
   long r = call(G3_SUBMIT, 0, 0, 0, buf, 4 * (size_t)buf_len, 0, 0);
   if (r < 0) failed("commands", r);
   return (int)r;
}

static int keep(uint32_t handle, uint32_t level, uint32_t stride, uint32_t layer_stride, const struct pipe_box *box)
{
   cur.res = handle; cur.level = level; cur.stride = stride; cur.layer_stride = layer_stride; cur.box = *box;
   return 0;
}
int virgl_vtest_send_transfer_get(struct virgl_vtest_winsys *vws, uint32_t handle, uint32_t level, uint32_t stride,
                                  uint32_t layer_stride, const struct pipe_box *box, uint32_t data_size, uint32_t offset)
{
   return keep(handle, level, stride, layer_stride, box);
}
int virgl_vtest_send_transfer_put(struct virgl_vtest_winsys *vws, uint32_t handle, uint32_t level, uint32_t stride,
                                  uint32_t layer_stride, const struct pipe_box *box, uint32_t data_size, uint32_t offset)
{
   return keep(handle, level, stride, layer_stride, box);
}

/* The kept transfer in pieces of at most G3_MAX bytes (a message's most): whole if
 * it fits, else a buffer by its bytes, a texture by rows, layer by layer (not a
 * compressed one: its rows are blocks). each() does one, its pixels at data + at. */
static int pieces(uint32_t size, int (*each)(void *arg, const struct pipe_box *b, uint32_t stride, uint32_t at, uint32_t n), void *arg)
{
   const struct pipe_box all = cur.box;
   if (size <= G3_MAX) return each(arg, &all, cur.stride, 0, size);
   struct pipe_box b = all;
   int r = 0;
   if (all.height == 1 && all.depth == 1 && (uint32_t)all.width == size) {
      for (uint32_t at = 0; at < size && !r; at += G3_MAX) {
         b.x = all.x + (int)at;
         b.width = (int)(size - at < G3_MAX ? size - at : G3_MAX);
         r = each(arg, &b, 0, at, (uint32_t)b.width);
      }
      return r;
   }
   uint32_t layer = size / (uint32_t)all.depth, stride = cur.stride ? cur.stride : layer / (uint32_t)all.height;
   if (!stride || stride > G3_MAX || (uint64_t)stride * (uint32_t)all.height != layer) { failed("pixels: too many at once", -90); return -1; }
   uint32_t most = G3_MAX / stride;
   for (int z = 0; z < all.depth; z++)
      for (uint32_t y = 0; y < (uint32_t)all.height && !r; y += most) {
         uint32_t rows = (uint32_t)all.height - y < most ? (uint32_t)all.height - y : most;
         b.y = all.y + (int)y; b.height = (int)rows;
         b.z = all.z + z; b.depth = 1;
         r = each(arg, &b, stride, (uint32_t)z * layer + y * stride, rows * stride);
      }
   return r;
}

static int put_one(void *arg, const struct pipe_box *b, uint32_t stride, uint32_t at, uint32_t n)
{
   uint8_t *m = malloc(G3_BOX + (size_t)n);       /* (a message is one piece) */
   if (!m) return -1;
   uint32_t box[6] = { b->x, b->y, b->z, b->width, b->height, b->depth };
   memcpy(m, box, sizeof box);
   memcpy(m + G3_BOX, (uint8_t *)arg + at, n);
   long r = call(G3_PUT, cur.res, G3_HEAD(cur.level, stride), b->depth > 1 ? cur.layer_stride : 0, m, G3_BOX + (size_t)n, 0, 0);
   free(m);
   if (r < 0) failed("pixels to the card", r);
   return (int)r;
}
int virgl_vtest_send_transfer_put_data(struct virgl_vtest_winsys *vws, void *data, uint32_t data_size)
{
   return pieces(data_size, put_one, data);
}

struct get { uint8_t *data; uint32_t stride; enum pipe_format format; };
static int get_one(void *arg, const struct pipe_box *box, uint32_t stride, uint32_t at, uint32_t n)
{
   struct get *g = arg;
   uint32_t rows = util_format_get_nblocksy(g->format, box->height), layers = (uint32_t)box->depth;
   uint32_t len = util_format_get_stride(g->format, box->width), layer = n / layers;
   uint32_t a[7] = { n, box->x, box->y, box->z, box->width, box->height, box->depth };
   uint8_t *b = malloc(n);
   if (!b) return -1;
   long r = call(G3_GET, cur.res, G3_HEAD(cur.level, stride), box->depth > 1 ? cur.layer_stride : 0, a, sizeof a, b, n);
   if (r < 0) failed("pixels from the card", r);
   else
      for (uint32_t z = 0; z < layers; z++)
         for (uint32_t y = 0; y < rows; y++) {
            size_t o = (size_t)z * layer + (size_t)y * g->stride;
            if (o + len <= n) memcpy(g->data + at + o, b + o, len);   /* (what lies between the rows stays) */
         }
   free(b);
   return r < 0 ? (int)r : 0;
}
int virgl_vtest_recv_transfer_get_data(struct virgl_vtest_winsys *vws, void *data, uint32_t data_size, uint32_t stride,
                                       const struct pipe_box *box, uint32_t format)
{
   struct get g = { data, stride, format };
   return pieces(data_size, get_one, &g);
}

int virgl_vtest_busy_wait(struct virgl_vtest_winsys *vws, int handle, int flags) { return 0; }

uint32_t virgl_vtest_send_create_blob(struct virgl_vtest_winsys *vws, uint32_t size, uint32_t blob_id, int *fd) { return 0; }
