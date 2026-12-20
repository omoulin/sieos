/*
 * vgpu.c - The 3D card of QEMU (virtio-gpu with "virgl": -device
 * virtio-gpu-gl-pci), a driver: port "gpu3d" (mk/gpu3d.h, docs/gl.md).
 *
 * The card takes OpenGL-like commands (virgl's: shaders, draws) and has
 * the PC's own graphics card run them. Mesa's virgl driver, in each
 * program, makes the commands; we give each program a context and number
 * the resources (textures, buffers), so none can touch another's, and
 * move pixels. The screen is atlas's if it asks (G3_SCREEN): its picture is
 * a texture too (PIC), drawn over the programs' windows into what is shown
 * (OUT, copied to SHOWN, the screen, once whole), in a context of ours:
 * each a rectangle of four corners (VERTS).
 *
 * One queue, one command at a time: a request in memory the card reads
 * (DMA), a reply in memory it writes. Every resource has the same piece of
 * memory (pix) as its backing: a transfer uses it from its start, and only
 * one is under way. A message's data arrives there directly. Polled: most
 * commands take microseconds; a longer one sleeps between looks.
 *
 * In the package "gl"; started by init when the first program asks, ended
 * when no program has a context. With no such card it answers -ENOENT.
 *
 * Part of SIEOS. (c) Olivier Moulin. SPDX-License-Identifier: GPL-3.0-only
 */
#include "mk.h"
#include "virtio.h"
#include "pci.h"
#include "mk/gpu3d.h"

#define VIRTIO_GPU 16
#define F_VIRGL    1u
enum { RES_UNREF = 0x102, SCANOUT, FLUSH, RES_ATTACH = 0x106, CAPSET_INFO = 0x108, CAPSET = 0x109,
       CTX_CREATE = 0x200, CTX_DESTROY, CTX_ATTACH, CTX_DETACH, RES_CREATE, TO_HOST, FROM_HOST, SUBMIT,
       R_OK = 0x1100, R_INFO = 0x1102, R_CAPSET = 0x1103 };
enum { D_NEXT = 1, D_WRITE = 2 };
#define NCTX 16                                  /* programs at once */
#define NRES 8192                                /* resources of all of them */
#define PAGE 4096u
#define OURS (NCTX + 1)                          /* our context, and its resources: */
enum { OUT = NRES + 1, PIC, VERTS, SHOWN, SMALL };

typedef struct { uint32_t type, flags; uint64_t fence; uint32_t ctx, ring; } hdr_t;
typedef struct { uint64_t addr; uint32_t len; uint16_t flags, next; } desc_t;

static vdev_t dev;
static desc_t *desc;
static volatile uint16_t *avail, *used;
static uint16_t qsize, last;
static uint8_t *req, *rsp, *pix;                 /* a request, its reply (a page each), then pixels or commands */
static uint64_t req_pa, rsp_pa, pix_pa;
static int ready, dead;                          /* the card is there; it stopped answering */
static uint32_t capid, capver, capsize;
static int ctx_pid[NCTX];                        /* whose context (its number - 1), 0: free */
static uint16_t res_w[NRES], res_h[NRES], res_fmt[NRES];   /* its size and pixels (virgl's number for them; 0: no picture) */
static int res_to[NRES];                         /* the program it is lent to (G3_LEND), or 0 */
static uint8_t res_ctx[NRES];                    /* a resource's context (its number - 1), 0: free */
static uint32_t res_next;
static int scr_pid, scr_w, scr_h, small;        /* whose the screen is (0: nobody's); SMALL is there */

static struct { char b[160]; size_t n; } line;
static void put(void *c, char ch) { (void)c; if (line.n < sizeof line.b) line.b[line.n++] = ch; }
static void say(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    line.n = 0;
    vformat(put, 0, fmt, ap);
    va_end(ap);
    sys_debug(line.b, line.n);
}

/* The request at pa (len bytes) to the card; its reply's type, or -EIO. */
static long ask(uint64_t pa, uint32_t len, uint32_t rlen)
{
    if (dead) return -EIO;
    memset(rsp, 0, sizeof(hdr_t));
    desc[0] = (desc_t){ pa, len, D_NEXT, 1 };
    desc[1] = (desc_t){ rsp_pa, rlen, D_WRITE, 0 };
    avail[2 + avail[1] % qsize] = 0;
    __atomic_store_n(&avail[1], (uint16_t)(avail[1] + 1), __ATOMIC_RELEASE);
    dma_wmb();
    vdev_notify(&dev, 0);
    int64_t t0 = sys_clock(), t;
    while (__atomic_load_n(&used[1], __ATOMIC_ACQUIRE) == last) {
        if ((t = sys_clock() - t0) > 10000000000L) { dead = 1; say("vgpu: the card does not answer: given up\n"); return -EIO; }
        if (t > 200000) sys_sleep(50000); else sys_yield();
    }
    last++;
    return ((volatile hdr_t *)rsp)->type;
}

static uint32_t *begin(uint32_t type, uint32_t ctx)   /* a request of that type -> where its words go */
{
    memset(req, 0, 160);
    *(hdr_t *)req = (hdr_t){ .type = type, .ctx = ctx };
    return (uint32_t *)(req + sizeof(hdr_t));
}
static long send(int words) { return ask(req_pa, (uint32_t)(sizeof(hdr_t) + 4 * (uint32_t)words), sizeof(hdr_t)) == R_OK ? 0 : -EIO; }

static int setup(void)
{
    if (vdev_find(&dev, VIRTIO_GPU)) return -1;
    pci_t p;                                      /* its interrupt off at the card: it raises its line when QEMU's window */
    for (int k = 0; !pci_scan(&p, 0, (0x1040 + VIRTIO_GPU) << 16 | 0x1AF4, ~0u, k); k++)   /* changes size, whatever the queue */
        pci_cfgw(&p, 4, (pci_cfg(&p, 4) & 0xFFFF) | 1 << 10);   /* says, and who shares the line (the sound) would be called for ever */
    vdev_status(&dev, 0);
    vdev_status(&dev, VS_ACK | VS_DRIVER);
    if (!(vdev_features(&dev) & F_VIRGL)) { say("vgpu: the card has no 3D (QEMU: -device virtio-gpu-gl-pci)\n"); return -1; }
    vdev_accept(&dev, F_VIRGL);
    if (!(qsize = vdev_qmax(&dev, 0))) return -1;
    size_t used_off = (18UL * qsize + 6 + PAGE - 1) & ~(size_t)(PAGE - 1);
    uint64_t pa;
    char *ring = dma_alloc(used_off + ((6 + 8UL * qsize + PAGE - 1) & ~(size_t)(PAGE - 1)), &pa);
    req = dma_alloc(2 * PAGE, &req_pa);
    pix = dma_alloc(PAGE + G3_MAX, &pix_pa);
    if ((long)ring < 0 || (long)req < 0 || (long)pix < 0) { say("vgpu: no memory\n"); return -1; }
    rsp = req + PAGE; rsp_pa = req_pa + PAGE;
    pix += PAGE; pix_pa += PAGE;                  /* (the end of the page before: a message's or a request's head) */
    desc = (desc_t *)ring;
    avail = (uint16_t *)(ring + 16UL * qsize);
    used = (uint16_t *)(ring + used_off);
    avail[0] = 1;                                 /* no interrupts */
    vdev_qset(&dev, 0, qsize, pa);
    vdev_status(&dev, VS_ACK | VS_DRIVER | VS_OK);
    for (uint32_t i = 0; i < 8; i++) {            /* what it can do: virgl's set 2 if it has it, else 1 */
        begin(CAPSET_INFO, 0)[0] = i;
        if (ask(req_pa, sizeof(hdr_t) + 8, sizeof(hdr_t) + 16) != R_INFO) break;
        uint32_t *r = (uint32_t *)(rsp + sizeof(hdr_t));
        if ((r[0] == 1 || r[0] == 2) && r[0] > capid && r[2] && r[2] <= PAGE - sizeof(hdr_t)) { capid = r[0]; capver = r[1]; capsize = r[2]; }
    }
    if (!capid) { say("vgpu: the card has no virgl\n"); return -1; }
    say("vgpu: virtio-gpu with 3D (virgl capability set %d, version %d)\n", (int)capid, (int)capver);
    return 0;
}

static void res_free(uint32_t r)
{
    uint32_t *q = begin(CTX_DETACH, res_ctx[r - 1]);
    q[0] = r;
    send(2);
    begin(RES_UNREF, 0)[0] = r;
    send(2);
    res_ctx[r - 1] = 0; res_to[r - 1] = 0;
}

static void ctx_end(int c)
{
    for (uint32_t r = 1; r <= NRES; r++) if (res_ctx[r - 1] == c) res_free(r);
    begin(CTX_DESTROY, (uint32_t)c);
    send(0);
    ctx_pid[c - 1] = 0;
}

/* ---- the screen */
static long own(uint32_t r, uint32_t bind, int w, int h)   /* a texture of ours, B8G8R8A8, or (h 0) w bytes -> 0 */
{
    uint32_t *q = begin(RES_CREATE, OURS);
    q[0] = r; q[1] = h ? 2 : 0; q[2] = h ? 1 : 64; q[3] = bind; q[4] = (uint32_t)w; q[5] = h ? (uint32_t)h : 1; q[6] = q[7] = 1;
    if (send(12)) return -EIO;
    q = begin(RES_ATTACH, 0);
    q[0] = r; q[1] = 1;
    q[2] = (uint32_t)pix_pa; q[3] = (uint32_t)(pix_pa >> 32); q[4] = G3_MAX;
    if (send(6)) return -EIO;
    begin(CTX_ATTACH, OURS)[0] = r;
    return send(2);
}
static void scanout(uint32_t r, uint32_t type)   /* r on the screen (0: none), or what changed of it shown: all */
{
    uint32_t *q = begin(type, 0);
    q[2] = (uint32_t)scr_w; q[3] = (uint32_t)scr_h;
    if (type == SCANOUT) q[5] = r; else q[4] = r;
    send(6);
}
/* Commands for our context (virgl's: virgl_protocol.h in Mesa), being written. */
static uint32_t *cmd;
static int ncmd;
static void cmds(void) { cmd = begin(SUBMIT, OURS); ncmd = 0; }
static long cmds_send(void) { cmd[0] = (uint32_t)ncmd * 4; return send(2 + ncmd); }
static void word(uint32_t v) { if (ncmd < (int)(PAGE / 4) - 16) cmd[2 + ncmd++] = v; }
static void words(const uint32_t *v, int n) { while (n-- > 0) word(*v++); }
#define CMD(op, obj, ...) do { const uint32_t v_[] = { __VA_ARGS__ }; \
        word((uint32_t)(op) | (uint32_t)(obj) << 8 | (uint32_t)(sizeof v_ / 4) << 16); words(v_, (int)(sizeof v_ / 4)); } while (0)
enum { C_CREATE = 1, C_BIND, C_DESTROY, C_VIEWPORT, C_TARGET, C_VERTS, C_DRAW = 8, C_WRITE, C_VIEWS, C_CONST = 12, C_CLIP = 15, C_BLIT, C_COPY, C_SAMPLER, C_SHADER = 31 };
enum { O_BLEND = 1, O_RASTER, O_DSA, O_SHADER, O_LAYOUT, O_VIEW, O_SAMPLER, O_SURFACE };
enum { H_PLAIN = 1, H_OVER, H_RASTER, H_DSA, H_VS, H_FS, H_LAYOUT, H_OUT, H_PIC, H_SHARP, H_SMOOTH, H_WIN };   /* (our objects) */

static uint32_t ratio(int64_t a, int64_t b)      /* a / b as the bits of a 32-bit float (b > 0) */
{
    if (!a) return 0;
    uint32_t sign = a < 0 ? 1u << 31 : 0, e = 127 + 23;
    uint64_t n = (uint64_t)(a < 0 ? -a : a) << 23, d = (uint64_t)b;
    while (n / d >= 1u << 24) { d <<= 1; e++; }
    while (n / d < 1u << 23) { n <<= 1; e--; }
    return sign | (e - 23) << 23 | ((uint32_t)(n / d) & 0x7fffff);
}
static void shader(uint32_t h, uint32_t kind, const char *text)
{
    uint32_t t[96] = { 0 }, len = (uint32_t)strlen(text) + 1, n = (len + 3) / 4;
    memcpy(t, text, len);
    word(C_CREATE | O_SHADER << 8 | (5 + n) << 16);
    word(h); word(kind); word(len); word(300); word(0);
    words(t, (int)n);
    CMD(C_SHADER, 0, h, kind);
}
static void sampler(uint32_t h, uint32_t smooth)   /* (edges held; no smaller versions) */
{
    CMD(C_CREATE, O_SAMPLER, h, 2 | 2 << 3 | 2 << 6 | smooth << 9 | 2 << 11 | smooth << 13, 0, 0, 0, 0, 0, 0, 0);
}
static void view(uint32_t h, uint32_t r, uint32_t fmt) { CMD(C_CREATE, O_VIEW, h, r, fmt | 2u << 24, 0, 0, 0 | 1 << 3 | 2 << 6 | 3 << 9); }
static long pipeline(void)                       /* all that stays the same from picture to picture */
{
    uint32_t one = ratio(1, 1), half = ratio(1, 2);
    cmds();
    CMD(C_CREATE, O_BLEND, H_PLAIN, 0, 0, 15u << 27, 0, 0, 0, 0, 0, 0, 0);
    CMD(C_CREATE, O_BLEND, H_OVER, 0, 0, 1 | 1 << 4 | 0x13 << 9 | 1 << 17 | 0x13 << 22 | 15u << 27, 0, 0, 0, 0, 0, 0, 0);   /* (s + d (1 - s's A)) */
    CMD(C_CREATE, O_RASTER, H_RASTER, 1 << 1 | 1 << 14 | 1 << 29, one, 0, 0, one, 0, 0, 0);   /* (clipped to C_CLIP) */
    CMD(C_CREATE, O_DSA, H_DSA, 0, 0, 0, 0);
    CMD(C_CREATE, O_LAYOUT, H_LAYOUT, 0, 0, 0, 31);       /* (a corner: four floats) */
    CMD(C_CREATE, O_SURFACE, H_OUT, OUT, 1, 0, 0);
    view(H_PIC, PIC, 1);
    sampler(H_SHARP, 0);
    sampler(H_SMOOTH, 1);
    shader(H_VS, 0, "VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nDCL OUT[1], GENERIC[0]\nDCL CONST[0][0..1]\nIMM[0] FLT32 { 0.0, 1.0, 0.0, 0.0 }\n"
                    "MAD OUT[0].xy, IN[0].xyxy, CONST[0][0].zwzw, CONST[0][0].xyxy\nMOV OUT[0].zw, IMM[0].xxxy\n"
                    "MAD OUT[1], IN[0].xyxy, CONST[0][1].zwzw, CONST[0][1].xyxy\nEND\n");
    shader(H_FS, 1, "FRAG\nDCL IN[0], GENERIC[0], LINEAR\nDCL OUT[0], COLOR\nDCL SAMP[0]\nDCL SVIEW[0], 2D, FLOAT\n"
                    "TEX OUT[0], IN[0], SAMP[0], 2D\nEND\n");
    CMD(C_BIND, O_RASTER, H_RASTER);
    CMD(C_BIND, O_DSA, H_DSA);
    CMD(C_BIND, O_LAYOUT, H_LAYOUT);
    CMD(C_TARGET, 0, 1, 0, H_OUT);
    CMD(C_VIEWPORT, 0, 0, ratio(scr_w, 2), ratio(scr_h, 2), half, ratio(scr_w, 2), ratio(scr_h, 2), half);
    CMD(C_WRITE, 0, VERTS, 0, 0, 0, 0, 0, 0, 0, 64, 1, 1, 0, 0, 0, 0, one, 0, 0, 0, 0, one, 0, 0, one, one, 0, 0);   /* (four corners) */
    CMD(C_VERTS, 0, 16, 0, VERTS);
    return cmds_send();
}
static void put_at(const int32_t *d, int flip)   /* what draw() fills: box d of the screen, all of a texture in it. Sent as
                                                  * constants, in order with the draws: a vertex buffer is written at once, under
                                                  * draws that still wait (a piece of the screen went undrawn) */
{
    CMD(C_CONST, 0, 0, 0, ratio(2 * d[0] - scr_w, scr_w), ratio(2 * d[1] - scr_h, scr_h), ratio(2 * (d[2] - d[0]), scr_w), ratio(2 * (d[3] - d[1]), scr_h),
        0, flip ? ratio(1, 1) : 0, ratio(1, 1), ratio(flip ? -1 : 1, 1));
}
static void draw(uint32_t tex, int smooth)        /* that texture where put_at said */
{
    CMD(C_VIEWS, 0, 1, 0, tex);
    CMD(C_SAMPLER, 0, 1, 0, smooth ? H_SMOOTH : H_SHARP);
    CMD(C_DRAW, 0, 0, 4, 5, 0, 1, 0, 0, 0, 0, 0, ~0u, 0);
}

static void screen_end(void)
{
    if (!scr_pid) return;
    scanout(0, SCANOUT);
    for (uint32_t r = OUT; r <= SMALL; r++) if (r != SMALL || small) { begin(RES_UNREF, 0)[0] = r; send(2); }
    begin(CTX_DESTROY, OURS);
    send(0);
    scr_pid = small = 0;
}
static long screen(int pid, int w, int h)
{
    screen_end();
    if (!w && !h) return 0;
    if (w < 64 || h < 64 || w > 8192 || h > 8192) return -EINVAL;
    uint32_t *q = begin(CTX_CREATE, OURS);
    q[0] = 5;
    memcpy(q + 2, "sieos", 5);
    if (send(18)) return -EIO;
    scr_pid = pid; scr_w = w; scr_h = h;
    long e = own(SHOWN, 1u << 18 | 8 | 2, w, h);
    if (!e) e = own(OUT, 8 | 2, w, h);
    if (!e) e = own(PIC, 8 | 2, w, h);
    if (!e) e = own(VERTS, 1 << 4, 64, 0);
    if (!e) e = pipeline();
    if (e) { screen_end(); return e; }
    scanout(SHOWN, SCANOUT);
    return 0;
}

static int lend(uint32_t r, int pid)             /* that program's texture (or lent to it), for our context -> it is */
{
    if (r < 1 || r > NRES || !res_ctx[r - 1] || !res_fmt[r - 1] || (ctx_pid[res_ctx[r - 1] - 1] != pid && res_to[r - 1] != pid)) return 0;
    begin(CTX_ATTACH, OURS)[0] = r;               /* (again: nothing happens) */
    return !send(2);
}
static int clip(const int32_t *a, const int32_t *b, int32_t *c)   /* what a and b share -> there is some */
{
    for (int i = 0; i < 2; i++) { c[i] = a[i] > b[i] ? a[i] : b[i]; c[i + 2] = a[i + 2] < b[i + 2] ? a[i + 2] : b[i + 2]; }
    return c[0] < c[2] && c[1] < c[3];
}
static long show(const uint8_t *in, uint64_t len)
{
    static int32_t dirty[4];
    static int more;                             /* (a box before this one waits to be shown with it) */
    g3_show_t s;
    if (len < sizeof s) return -EINVAL;
    memcpy(&s, in, sizeof s);
    int w = s.x1 - s.x0, h = s.y1 - s.y0;
    if (s.x0 < 0 || s.y0 < 0 || s.x1 > scr_w || s.y1 > scr_h || w <= 0 || h <= 0 || s.nwin > G3_WINS) return -EINVAL;
    if (s.flags & G3_PIXELS) {
        if (len != sizeof s + (uint64_t)w * (uint64_t)h * 4) return -EINVAL;
        uint32_t *q = begin(TO_HOST, OURS);
        q[0] = (uint32_t)s.x0; q[1] = (uint32_t)s.y0; q[3] = (uint32_t)w; q[4] = (uint32_t)h; q[5] = 1;
        q[6] = sizeof s - G3_BOX;
        q[8] = PIC; q[10] = (uint32_t)w * 4;
        long e = send(12);
        if (e) return e;
    }
    /* each a rectangle, clipped to the box: the windows, then the picture over them (its first row the top
     * one, theirs the lowest) */
    const int32_t all[4] = { 0, 0, scr_w, scr_h };
    int32_t box[4] = { s.x0, s.y0, s.x1, s.y1 }, c[4];
    int n = 0, which[G3_WINS];
    for (uint32_t i = 0; i < s.nwin; i++)
        if (s.win[i].w > 0 && s.win[i].h && clip(&s.win[i].x0, box, c) && lend(s.win[i].res, s.win[i].pid)) {
            which[n++] = (int)i;
        }
    cmds();
    CMD(C_CLIP, 0, 0, (uint32_t)box[0] | (uint32_t)box[1] << 16, (uint32_t)box[2] | (uint32_t)box[3] << 16);
    CMD(C_BIND, O_BLEND, H_PLAIN);
    for (int i = 0; i < n; i++) {
        uint32_t r = s.win[which[i]].res;
        const int32_t *d = &s.win[which[i]].x0;
        view(H_WIN, r, res_fmt[r - 1]);
        put_at(d, s.win[which[i]].h > 0);
        draw(H_WIN, d[2] - d[0] != s.win[which[i]].w || d[3] - d[1] != (s.win[which[i]].h < 0 ? -s.win[which[i]].h : s.win[which[i]].h));
        CMD(C_DESTROY, O_VIEW, H_WIN);
    }
    if (n) CMD(C_BIND, O_BLEND, H_OVER);
    put_at(all, 0);
    draw(H_PIC, 0);
    /* what changed goes to the screen once it is whole: the PC may look at any moment */
    for (int i = 0; i < 2; i++) { if (!more || box[i] < dirty[i]) dirty[i] = box[i]; if (!more || box[i + 2] > dirty[i + 2]) dirty[i + 2] = box[i + 2]; }
    more = !!(s.flags & G3_MORE);
    if (!more) CMD(C_COPY, 0, SHOWN, 0, (uint32_t)dirty[0], (uint32_t)dirty[1], 0, OUT, 0, (uint32_t)dirty[0], (uint32_t)dirty[1], 0,
                    (uint32_t)(dirty[2] - dirty[0]), (uint32_t)(dirty[3] - dirty[1]), 1);
    long e = cmds_send();
    if (!e && !more) scanout(SHOWN, FLUSH);
    return e;
}
static long shrunk(uint32_t r, int pid, int w, int h, int top)   /* its pixels at pix -> their size */
{
    if (w < 1 || h < 1 || w > 64 || h > 64) return -EINVAL;
    if (!lend(r, pid)) return -EBADF;
    if (!small && own(SMALL, 8 | 2, 64, 64)) return -EIO;
    small = 1;
    cmds();                                       /* (the card's "blit": smoothly, the top row first) */
    CMD(C_BLIT, 0, 0xf | 1 << 8, 0, 0, SMALL, 0, 1, 0, 0, 0, (uint32_t)w, (uint32_t)h, 1,
        r, 0, res_fmt[r - 1], 0, top ? 0 : res_h[r - 1], 0, res_w[r - 1], top ? res_h[r - 1] : (uint32_t)-(int)res_h[r - 1], 1);
    if (cmds_send()) return -EIO;
    uint32_t *q = begin(FROM_HOST, OURS);
    q[3] = (uint32_t)w; q[4] = (uint32_t)h; q[5] = 1;
    q[8] = SMALL; q[10] = (uint32_t)w * 4;
    return send(12) ? -EIO : w * h * 4;
}

static int sweep(void)                            /* the contexts of programs that are gone: ended -> how many are left */
{
    int n = 0;
    if (scr_pid && SYS(SYS_KILL, scr_pid, 0) == -ESRCH) screen_end();
    n = !!scr_pid;
    for (int c = 1; c <= NCTX; c++) {
        if (!ctx_pid[c - 1]) continue;
        if (SYS(SYS_KILL, ctx_pid[c - 1], 0) == -ESRCH) ctx_end(c); else n++;
    }
    return n;
}

static int ctx_of(int pid, int make)              /* its context, made if need be; 0: none */
{
    for (int c = 1; c <= NCTX; c++) if (ctx_pid[c - 1] == pid) return c;
    if (!make) return 0;
    sweep();
    for (int c = 1; c <= NCTX; c++) {
        if (ctx_pid[c - 1]) continue;
        uint32_t *q = begin(CTX_CREATE, (uint32_t)c);
        q[0] = 5;
        memcpy(q + 2, "sieos", 5);
        if (send(18)) return 0;
        ctx_pid[c - 1] = pid;
        return c;
    }
    return 0;
}

static long create(int c, const uint32_t *a)
{
    uint32_t r = 0;
    for (uint32_t i = 0; i < NRES && !r; i++) if (!res_ctx[(res_next + i) % NRES]) r = (res_next + i) % NRES + 1;
    if (!r) return -ENOMEM;
    uint32_t v[10];
    memcpy(v, a, sizeof v);
    uint32_t *q = begin(RES_CREATE, (uint32_t)c);
    q[0] = r;
    memcpy(q + 1, v, sizeof v);
    if (send(12)) return -EIO;
    q = begin(RES_ATTACH, 0);                     /* its backing: pix, as all the others' */
    q[0] = r; q[1] = 1;
    q[2] = (uint32_t)pix_pa; q[3] = (uint32_t)(pix_pa >> 32); q[4] = G3_MAX;
    long e = send(6);
    if (!e) { begin(CTX_ATTACH, (uint32_t)c)[0] = r; e = send(2); }
    res_ctx[r - 1] = (uint8_t)c;
    res_w[r - 1] = (uint16_t)v[3]; res_h[r - 1] = (uint16_t)v[4];
    /* a picture that may be shown: 2D, 8 bits a colour (BGRA, BGRX, RGBA, RGBX), made to be drawn from: the card
     * would refuse another, and from then on all that the desktop draws */
    int fit = v[0] == 2 && (v[1] == 1 || v[1] == 2 || v[1] == 67 || v[1] == 134) && v[2] & 8 && v[8] < 2 &&
              v[3] - 1 < 16384 && v[4] - 1 < 16384;
    res_fmt[r - 1] = fit ? (uint16_t)v[1] : 0;
    if (e) { res_free(r); return e; }
    res_next = r % NRES;
    return r;
}

static long transfer(int c, int get, const msg_t *m, const uint32_t *box)
{
    uint32_t b[6];
    memcpy(b, box, sizeof b);
    uint32_t *q = begin(get ? FROM_HOST : TO_HOST, (uint32_t)c);
    memcpy(q, b, sizeof b);                       /* (q[6], q[7]: the offset in pix, 0) */
    q[8] = (uint32_t)m->w[1];
    q[9] = (uint32_t)(m->w[2] >> 32);
    q[10] = (uint32_t)m->w[2];
    q[11] = (uint32_t)m->w[3];
    return send(12);
}

int main(int argc, char **argv)
{
    (void)argc; (void)argv;
    long port = port_create("gpu3d");
    if (port < 0) { say("vgpu: no port (error %ld)\n", -port); return 1; }
    ready = !setup();
    uint8_t *none = 0;
    if (!ready && !(none = malloc(PAGE))) return 1;
    uint8_t *in = ready ? pix - G3_BOX : none;    /* a message: a box, then its pixels, at pix */
    uint32_t cap = ready ? G3_BOX + G3_MAX : PAGE;
    uint64_t asked = 0, seen = 0;
    for (;;) {
        msg_t m = { .rbuf = in, .rlen = cap };
        long from = ipc_recv(port, &m), r;
        if (from <= 0) continue;
        if (m.w[0] == SVC_MAYSTOP) {
            r = maystop_answer(&m, asked, &seen, ready && sweep());
            reply_val(from, r);
            if (!r) return 0;
            continue;
        }
        asked++;
        msg_t a = { 0 };
        uint32_t res = (uint32_t)m.w[1];
        int c = ready ? ctx_of(m.pid, m.w[0] == G3_CREATE || m.w[0] == G3_SUBMIT) : 0;
        int mine = c && res >= 1 && res <= NRES && res_ctx[res - 1] == c;
        if (!ready) r = -ENOENT;
        else if (m.rlen > cap) r = -EMSGSIZE;
        else switch (m.w[0]) {
        case G3_CAPS: {
            uint32_t *q = begin(CAPSET, 0);
            q[0] = capid; q[1] = capver;
            r = ask(req_pa, sizeof(hdr_t) + 8, (uint32_t)sizeof(hdr_t) + capsize) == R_CAPSET ? (long)capsize : -EIO;
            if (r > 0) { a.sbuf = rsp + sizeof(hdr_t); a.slen = capsize; }
            break;
        }
        case G3_CREATE: r = !c ? -ENOMEM : m.rlen != 40 ? -EINVAL : create(c, (uint32_t *)in); break;
        case G3_UNREF:  r = mine ? (res_free(res), 0) : -EBADF; break;
        case G3_LEND:   r = mine ? (res_to[res - 1] = (int)m.w[2], 0) : -EBADF; break;
        case G3_PUT:    r = !mine ? -EBADF : m.rlen < G3_BOX ? -EINVAL : transfer(c, 0, &m, (uint32_t *)in); break;
        case G3_GET: {
            uint64_t want = ((uint32_t *)in)[0];  /* (its first word: how many bytes; the box after it) */
            r = !mine ? -EBADF : m.rlen != G3_BOX + 4 || want > G3_MAX ? -EINVAL : 0;
            if (r) break;
            uint32_t box[6];
            memcpy(box, in + 4, sizeof box);
            memset(pix, 0, want);                 /* (never another program's pixels) */
            if (!(r = transfer(c, 1, &m, box))) { r = (long)want; a.sbuf = pix; a.slen = want; }
            break;
        }
        case G3_SUBMIT: {                         /* the commands came at `in`; their head goes just before */
            r = !c ? -ENOMEM : m.rlen % 4 || !m.rlen || m.rlen > G3_MAX ? -EINVAL : 0;
            if (r) break;
            hdr_t *h = (hdr_t *)(in - sizeof(hdr_t) - 8);
            *h = (hdr_t){ .type = SUBMIT, .ctx = (uint32_t)c };
            ((uint32_t *)(h + 1))[0] = (uint32_t)m.rlen;
            ((uint32_t *)(h + 1))[1] = 0;
            r = ask(pix_pa - G3_BOX - sizeof(hdr_t) - 8, (uint32_t)(sizeof(hdr_t) + 8 + m.rlen), sizeof(hdr_t)) == R_OK ? 0 : -EIO;
            break;
        }
        case G3_SCREEN: r = m.uid ? -EPERM : screen(m.pid, (int)(m.w[1] & 0xffff), (int)(m.w[1] >> 16 & 0xffff)); break;
        case G3_SHOW:   r = !scr_pid || m.pid != scr_pid ? -EPERM : show(in, m.rlen); break;
        case G3_SMALL:
            r = !scr_pid || m.pid != scr_pid ? -EPERM : shrunk(res, (int)m.w[2], (int)(m.w[3] & 0xffff), (int)(m.w[3] >> 16 & 0xffff), (int)(m.w[3] >> 32 & 1));
            if (r > 0) { a.sbuf = pix; a.slen = (uint64_t)r; }
            break;
        default: r = -ENOSYS;
        }
        a.w[0] = (uint64_t)r;
        ipc_reply(from, &a);
    }
}
