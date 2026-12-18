/*
 * vgpu.c - The 3D card of QEMU (virtio-gpu with "virgl": -device
 * virtio-gpu-gl-pci), a driver: port "gpu3d" (mk/gpu3d.h, docs/gl.md).
 *
 * The card takes OpenGL-like commands (virgl's: shaders, draws) and has
 * the PC's own graphics card run them. Mesa's virgl driver, in each
 * program, makes the commands; we give each program a context and number
 * the resources (textures, buffers), so none can touch another's, and
 * move pixels: the screen itself stays atlas's, on the other card.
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
#include "mk/gpu3d.h"

#define VIRTIO_GPU 16
#define F_VIRGL    1u
enum { RES_UNREF = 0x102, RES_ATTACH = 0x106, CAPSET_INFO = 0x108, CAPSET = 0x109,
       CTX_CREATE = 0x200, CTX_DESTROY, CTX_ATTACH, CTX_DETACH, RES_CREATE, TO_HOST, FROM_HOST, SUBMIT,
       R_OK = 0x1100, R_INFO = 0x1102, R_CAPSET = 0x1103 };
enum { D_NEXT = 1, D_WRITE = 2 };
#define NCTX 16                                  /* programs at once */
#define NRES 8192                                /* resources of all of them */
#define PAGE 4096u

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
static uint8_t res_ctx[NRES];                    /* a resource's context (its number - 1), 0: free */
static uint32_t res_next;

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
    res_ctx[r - 1] = 0;
}

static void ctx_end(int c)
{
    for (uint32_t r = 1; r <= NRES; r++) if (res_ctx[r - 1] == c) res_free(r);
    begin(CTX_DESTROY, (uint32_t)c);
    send(0);
    ctx_pid[c - 1] = 0;
}

static int sweep(void)                            /* the contexts of programs that are gone: ended -> how many are left */
{
    int n = 0;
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
        default: r = -ENOSYS;
        }
        a.w[0] = (uint64_t)r;
        ipc_reply(from, &a);
    }
}
