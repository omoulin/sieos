/*
 * audiod.c - The audio server, port "audio" (the protocol: mk/proto.h;
 * docs/audio.md): Intel High Definition Audio controllers (QEMU's
 * intel-hda and ich9-intel-hda, PC chipsets up to Raptor Lake; an NVIDIA
 * GPU's HDMI one) and their codecs (codec.c), or a Raspberry Pi's HDMI
 * ports and headphone jack (pi.c). One output and one input
 * stream, 48 kHz, 16-bit, stereo; the output to the speakers (analog), to
 * an HDMI / DisplayPort monitor with sound (AUDIO_OUT), on its controller,
 * or to Bluetooth headphones: then each write goes on to btd (its port
 * "btaudio") with the volume, not mixed.
 * Media keys (AUDIO_KEY: a headset's buttons) pause the writer (its
 * write waits), let it go, or tell it to stop or skip.
 *
 *   A controller: reset, then commands to a codec through the CORB (a ring
 *   we write) and answers through the RIRB (one it writes), polled.
 *
 *   Each stream: a 128 KiB ring in DMA memory, 8 periods of 16 KiB, an
 *   interrupt at the end of each. Each program that writes has its own place
 *   in the output ring: what it sends is added to what others put there, at
 *   its own volume (AUDIO_APP); one that comes late goes on a little ahead of
 *   what plays now. A read is answered straight out of the ring. What the output stream has played is zeroed, so it plays silence
 *   when writes stop coming, and it stops a period after all is played (what
 *   the codec still holds); the input stream records while someone reads,
 *   and stops when nobody does.
 *
 *   Intel's chipsets (Linux, sound/pci/hda/hda_intel.c): traffic class 0
 *   (TCSEL); on PCHs, snooped DMA and no clock gating while the link resets
 *   (Skylake on). A controller whose PCI class says "audio device" (0401)
 *   instead of HDA (0403) has its DSP (SST/SOF) on: the HDA part still
 *   works, but microphones wired to the DSP do not. Skylake on, the
 *   capability list: the DSP's processing pipe kept out of the way (PPCTL),
 *   and a link left at 6 MHz by the firmware moved to 24 MHz (Ice Lake on:
 *   multi-link LCTL.SCF, as Linux's intel_init_lctl).
 *
 * Part of SIEOS. (c) Olivier Moulin. SPDX-License-Identifier: GPL-3.0-only
 */
#include "pci.h"

enum { GCAP = 0x00, GCTL = 0x08, STATESTS = 0x0E, INTCTL = 0x20, INTSTS = 0x24,
       CORBLBASE = 0x40, CORBUBASE = 0x44, CORBWP = 0x48, CORBRP = 0x4A, CORBCTL = 0x4C, CORBSIZE = 0x4E,
       RIRBLBASE = 0x50, RIRBUBASE = 0x54, RIRBWP = 0x58, RINTCNT = 0x5A, RIRBCTL = 0x5C, RIRBSTS = 0x5D,
       RIRBSIZE = 0x5E, SD0 = 0x80 };
enum { SD_CTL = 0, SD_STS = 3, SD_LPIB = 4, SD_CBL = 8, SD_LVI = 0xC, SD_FMT = 0x12, SD_BDPL = 0x18, SD_BDPU = 0x1C };
#define RING (128 << 10)
#define PER  (16 << 10)

typedef struct {                                 /* a controller */
    volatile uint8_t *regs;
    uint32_t *corb;
    volatile uint32_t *rirb;
    unsigned cwp, rrp;
    int irq, iss;                                /* its line; input streams (the first output one's index) */
    uint64_t bdl;                                /* its buffer lists' bus address (input, then output) */
} hda_t;
#include "codec.c"

typedef struct {
    hda_t *c;                                    /* its controller */
    int sd;                                      /* its registers' offset */
    uint8_t *ring;
    uint32_t hp, pos, n;                         /* the controller's place (whole periods); ours; bytes queued or recorded */
    uint32_t bit, tag, run, drain;               /* INTSTS bit, stream tag, running, playing a last silence */
    long tok;                                    /* a client waiting (0: none) ... */
    uint64_t want;                               /* ... for a read: how much it can take */
} stream_t;

static hda_t hc[2];
static int nh, bt;                               /* bt: playing to Bluetooth headphones */
static long btp;
static stream_t out, in;                         /* (out: pos and n are not used: each writer has its own) */

/* The programs that play. Places are counted in bytes since the stream
 * started; a place's byte in the ring is at % RING. */
#define NAPP 16
#define AHEAD 8192                               /* a late writer goes on this far ahead of the controller (43 ms) */
typedef struct { long pid, tok; uint64_t at, used; int gain, paused, key; } app_t;   /* at: its next byte; tok: its write waits; used: when it last wrote */
static app_t app[NAPP], *last;                   /* last: the last that started playing: media keys are for it */
static uint64_t base, end;                       /* the place of out.hp; where the last sound ends */
static uint64_t stage[4096];                     /* a write lands here, then is mixed */
#if defined(__aarch64__) || defined(PI_HOST)     /* (PI_HOST: tests/pisound) */
#define HAS_PI 1
#include "pi.c"
#define PI pi.on
#define SCAN(log) (PI ? pi_scan(log) : hdmi_scan(log))
#define ANALOG (ach || pi.pwm)
#else                                            /* (no Pi: nothing of it left) */
#define PI 0
#define SCAN(log) hdmi_scan(log)
#define ANALOG ach
#define pi_start() 0
#define pi_where() 0
#define pi_stop() (void)0
#define pi_put(at, n) (void)0
#endif

static app_t *app_of(long pid)                   /* its slot, or the one not used for the longest */
{
    app_t *old = 0;
    for (app_t *a = app; a < app + NAPP; a++) {
        if (a->pid == pid) return a;
        if (!a->tok && (!old || a->used < old->used)) old = a;
    }
    if (old) *old = (app_t){ .pid = pid, .gain = 100 };
    return old;
}
static void wake(void)                           /* the writes that wait: send again */
{
    for (app_t *a = app; a < app + NAPP; a++) if (a->tok && !a->paused) { reply_val(a->tok, 0); a->tok = 0; }
}
/* n bytes of stage added to the ring from place at on. */
static void mix(uint64_t at, uint32_t n, int gain)
{
    const int16_t *s = (const int16_t *)stage;
    int16_t *d = (int16_t *)out.ring;
    uint32_t i = at % RING / 2;
    for (uint32_t k = 0; k < n / 2; k++, i = (i + 1) % (RING / 2)) {
        int v = d[i] + (gain == 100 ? s[k] : s[k] * gain / 100);
        d[i] = (int16_t)(v > 32767 ? 32767 : v < -32768 ? -32768 : v);
    }
}

static long bt_call(msg_t *m)                    /* btd's port "btaudio" -> w[0] or -error */
{
    long e = btp > 0 || (btp = port_find("btaudio")) > 0 ? ipc_call(btp, m) : -ENOENT;
    if (e < 0) btp = 0;
    return e < 0 ? e : (long)m->w[0];
}

static void volume(int v)                        /* (as AUDIO_VOL's w[1]) */
{
    vol = v < 0 ? 0 : v & (AUDIO_MUTE | 0xFF);
    if ((vol & 0xFF) > 100) vol = (vol & AUDIO_MUTE) | 100;
    if (!PI) set_vol(); else if (out.run) pi_put(base, RING);   /* (the Pi's: in the words; what is queued too) */
    msg_t f = { .w = { AUDIO_VOL, (uint64_t)vol } };   /* (headphones with absolute volume) */
    if (bt) bt_call(&f);
}

static uint8_t  r8(int r)              { return h->regs[r]; }
static void     w8(int r, uint8_t v)   { h->regs[r] = v; }
static void     w16(int r, uint16_t v) { *(volatile uint16_t *)(h->regs + r) = v; }
static uint32_t r32(int r)             { return mmio_r32(h->regs + r); }
static void     w32(int r, uint32_t v) { mmio_w32(h->regs + r, v); }
static int until(int r, uint8_t mask, uint8_t want)   /* 0 when the bits are so, -1 after 100 ms */
{
    for (long end = sys_clock() + 100000000; (r8(r) & mask) != want; ) if (sys_clock() > end) return -1;
    return 0;
}

/* A command to codec cad of controller h -> its answer (0 if none came).
 * v: 12-bit verb and 8-bit payload, or 4-bit verb and 16-bit payload. */
static uint32_t verb(int nid, uint32_t v)
{
    h->cwp = (h->cwp + 1) & 255;
    h->corb[h->cwp] = (uint32_t)cad << 28 | (uint32_t)nid << 20 | v;
    dma_wmb();
    w16(CORBWP, h->cwp);
    for (long end = sys_clock() + 100000000; r8(RIRBWP) == h->rrp; ) if (sys_clock() > end) return 0;
    h->rrp = (h->rrp + 1) & 255;
    w8(RIRBSTS, 5);                              /* (QEMU waits for this before the next answer) */
    return h->rirb[2 * h->rrp];
}

static void stop(stream_t *s)
{
    if (PI) pi_stop();
    else { h = s->c; w8(s->sd, 0); until(s->sd, 2, 0); }
    s->run = s->drain = s->hp = s->pos = s->n = 0;
    if (s == &out) { base = end = 0; for (app_t *a = app; a < app + NAPP; a++) a->at = 0; }
}
static void start(stream_t *s)
{
    int r = s->sd;
    h = s->c;
    w8(r, 1); until(r, 1, 1);                    /* reset */
    w8(r, 0); until(r, 1, 0);
    w8(r + 2, s->tag << 4);
    w32(r + SD_CBL, RING); w16(r + SD_LVI, RING / PER - 1); w16(r + SD_FMT, FMT);
    uint64_t b = h->bdl + (s == &out ? 128 : 0);
    w32(r + SD_BDPL, (uint32_t)b); w32(r + SD_BDPU, (uint32_t)(b >> 32));
    w8(r, 6);                                    /* run, interrupt at each period's end */
    s->run = 1;
}
static uint32_t where(stream_t *s) { return (PI ? pi_where() : r32(s->sd + SD_LPIB)) % RING; }   /* (h: its controller) */
/* Whole periods the controller finished since last time. */
static uint32_t advance(stream_t *s)
{
    uint32_t at = where(s) / PER * PER, d = (at + RING - s->hp) % RING;
    s->hp = at;
    return d;
}
static void reply_read(void)
{
    uint32_t n = in.n < RING - in.pos ? in.n : RING - in.pos;
    if (n > in.want) n = (uint32_t)in.want;
    msg_t m = { .w = { n }, .sbuf = in.ring + in.pos, .slen = n };
    ipc_reply(in.tok, &m);
    in.tok = 0; in.pos = (in.pos + n) % RING; in.n -= n;
}

/* Output k (0: analog, else sink k, nsink + 1: Bluetooth): the output stream moves to its controller. */
static void output(int k)
{
    if ((!k && !ANALOG) || k > nsink + 1) return;
    if (out.run) stop(&out);
    wake();
    if ((bt = k > nsink)) return;
    memset(out.ring, 0, RING);                   /* (what was queued: dropped) */
    if (PI) { if ((sel = k)) cur = sink[k - 1]; out.c = hc; return; }   /* (hc: there is an output) */
    route_out(k);
    out.c = k ? cur.c : ach;
    out.sd = SD0 + 0x20 * out.c->iss; out.bit = 1u << out.c->iss;
}

static void played(void)                         /* the output stream is a period or more further */
{
    uint32_t from = out.hp, d = advance(&out), a = RING - from < d ? RING - from : d;
    memset(out.ring + from, 0, a);               /* played: silence from now on */
    memset(out.ring, 0, d - a);
    if (PI) pi_put(base + RING, d);
    base += d;
    if (base >= end) {
        if (out.drain) stop(&out);
        else { out.drain = 1; end = base + PER; }   /* all played: one more period of silence (the codec's buffer) */
    }
    wake();                                      /* (there is room) */
}

static void interrupt(void)
{
#ifdef HAS_PI
    if (PI) { if (pi_interrupt() && out.run) played(); irq_ack(pi.irq & ~IRQ_LEVEL); return; }
#endif
    for (h = hc; h < hc + nh; h++) {
        uint32_t s = r32(INTSTS);
        if (out.c == h && s & out.bit) {
            w8(out.sd + SD_STS, 0x1C);
            played();
        }
        if (in.c == h && s & in.bit) {
            w8(in.sd + SD_STS, 0x1C);
            in.n += advance(&in);
            if (in.n > RING - 2 * PER) stop(&in);   /* nobody reads: stop recording */
            else if (in.tok && in.n) reply_read();
        }
        irq_ack(h->irq & ~IRQ_LEVEL);
    }
}

#if defined(__x86_64__) && !defined(PI_HOST)
/* An NVIDIA GPU's HDA function (its HDMI / DP sound), enabled if the
 * firmware hid it: bit 25 of its function 0's register 0x488, in the
 * extended configuration space (Intel's PCIEXBAR; Linux: quirk_nvidia_hda). */
static void nvidia(void)
{
    pci_t g;
    uint64_t x = (pci_read(0) & 0xFFFF) == 0x8086 ? pci_read(0x60) | (uint64_t)pci_read(0x64) << 32 : 0;
    for (int i = 0; x & 1 && !pci_scan(&g, 0, 0x10DE, 0xFFFF, i); i++) {
        volatile uint32_t *r = pci_cfg(&g, 8) >> 24 == 3 && !(g.at & 0x700) ? map_phys((x & 0x7FFC000000) + ((uint64_t)g.at << 4), 4096) : 0;
        if ((long)r <= 0 || r[0x488 / 4] & 1u << 25) continue;
        r[0x488 / 4] |= 1u << 25;
        printf("audiod: NVIDIA GPU at %02x:%02x.0: its HDA function enabled\n", g.at >> 16, g.at >> 11 & 31);
    }
}
#endif

/* A controller: reset, CORB and RIRB, buffer lists, its codecs -> 0 */
static int controller(pci_t *p, uint64_t rpa)
{
    uint64_t len, pa, cpa;
    h = &hc[nh];
    if (p->irq < 0 || !(pa = pci_bar(p, 0, &len)) || !len || (long)(h->regs = map_phys(pa, 0x4000)) < 0) return -1;
    int d = p->id >> 16, intel = (p->id & 0xFFFF) == 0x8086, pch = intel && !(d >= 0x2600 && d < 0x3000) && d >> 8 != 0x3A;   /* (ICHs: 26xx-2Fxx, 3Axx) */
    uint32_t cg = pci_cfg(p, 0x48);              /* (pch: a PCH, not an ICH; 0x48: CGCTL) */
    if (intel) pci_cfgw(p, 0x44, pci_cfg(p, 0x44) & ~7u);       /* TCSEL: traffic class 0 */
    if (pch) {
        pci_cfgw(p, 0x78, pci_cfg(p, 0x78) & ~0x800u);          /* snooped DMA (DEVC) */
        pci_cfgw(p, 0x48, cg & ~0x40u);          /* no clock gating while the link resets */
    }
    if ((p->id & 0xFFFF) == 0x10DE) pci_cfgw(p, 0x4C, pci_cfg(p, 0x4C) | 0x0F0101);   /* NVIDIA: snooped DMA */
    uint16_t gcap = (uint16_t)r32(GCAP);
    int iss = gcap >> 8 & 15, oss = gcap >> 12 & 15;
    printf("audiod: HDA %04x:%04x at %02x:%02x.%x, %s, HDA %d.%d, %d out and %d in streams, line %d\n",
           p->id & 0xFFFF, p->id >> 16, p->at >> 16, p->at >> 11 & 31, p->at >> 8 & 7,
           (pci_cfg(p, 8) >> 16 & 0xFF) == 1 ? "DSP mode (audio device class)" : "HDA mode",
           r8(3), r8(2), oss, iss, p->irq & ~IRQ_LEVEL);
    if (!oss) return -1;
    w32(INTCTL, 0);
    for (int i = 0; i < iss + oss; i++) w8(SD0 + 0x20 * i, 0);   /* streams the firmware ran */
    w8(CORBCTL, 0); w8(RIRBCTL, 0);
    w32(GCTL, 0);                                /* reset the link and the codecs */
    if (until(GCTL, 1, 0)) return -1;
    sys_sleep(100000);
    w32(GCTL, 1);
    if (until(GCTL, 1, 1)) return -1;
    for (uint32_t o = r32(0x14) & 0xFFFF, n = 0, c; intel && o >= 0x100 && o < 0x3F80 && n < 16; o = c & 0xFFFF, n++) {
        c = r32(o);                              /* (LLCH: the capability list) */
        if ((c >> 16 & 0xFFF) == 3 && r32(o + 4) >> 30) {   /* processing pipe: GPROCEN, PIE off */
            w32(o + 4, r32(o + 4) & ~(3u << 30));
            printf("audiod: the DSP's processing pipe was on: off\n");
        }
        if ((c >> 16 & 0xFFF) != 2) continue;
        uint32_t l = r32(o + 0x44), cap = r32(o + 0x40), scf = cap & 4 ? 2 : cap & 8 ? 3 : cap & 2 ? 1 : 0;
        if (l & 15 || !scf || (l >> 16 & 1) != (l >> 23 & 1)) continue;
        w32(o + 0x44, l & ~(1u << 16));          /* multi-link 0 at 6 MHz: off (SPA), to 24 MHz (SCF), on */
        for (int i = 0; i < 50 && r32(o + 0x44) >> 23 & 1; i++) sys_sleep(10000);
        w32(o + 0x44, (l & ~15u & ~(1u << 16)) | scf);
        w32(o + 0x44, (l & ~15u) | scf | 1u << 16);
        for (int i = 0; i < 50 && !(r32(o + 0x44) >> 23 & 1); i++) sys_sleep(10000);
        printf("audiod: link clock from 6 MHz to %d MHz (LCTL %x)\n", 6 << scf, r32(o + 0x44));
    }
    sys_sleep(1000000);                          /* the codecs say they are there (521 µs) */
    if (pch) pci_cfgw(p, 0x48, cg);

    uint8_t *page = dma_alloc(4096, &cpa);
    if ((long)page < 0) return -1;
    cpa += p->bus_off; rpa += p->bus_off;
    h->corb = (uint32_t *)page; h->rirb = (uint32_t *)(page + 1024);
    w32(CORBLBASE, (uint32_t)cpa); w32(CORBUBASE, (uint32_t)(cpa >> 32));
    w8(CORBSIZE, 2); w16(CORBWP, 0);             /* 256 entries */
    /* (the reset left both rings' pointers at 0) */
    w32(RIRBLBASE, (uint32_t)(cpa + 1024)); w32(RIRBUBASE, (uint32_t)((cpa + 1024) >> 32));
    w8(RIRBSIZE, 2); w16(RINTCNT, 1);
    w8(CORBCTL, 2); w8(RIRBCTL, 3);              /* both run ("interrupt" for QEMU's count; CIE stays off) */
    h->bdl = cpa + 3072;
    uint32_t *b = (uint32_t *)(page + 3072);     /* the input ring's list, then the output one's */
    for (int j = 0; j < 2 * RING / PER; j++, b += 4) {
        uint64_t a = rpa + (uint64_t)j * PER;
        b[0] = (uint32_t)a; b[1] = (uint32_t)(a >> 32); b[2] = PER; b[3] = 1;   /* interrupt at its end */
    }
    h->irq = p->irq; h->iss = iss;
    nh++;
    uint32_t codecs = r8(STATESTS) | r8(STATESTS + 1) << 8;
    printf("audiod: codecs on the link: %x\n", codecs);
    for (int a = 0; a < 15; a++) if (codecs >> a & 1) codec(a);
    w32(INTCTL, 1u << 31 | 1u << iss | (iss ? 1 : 0));
    return 0;
}

static int fmt(char *p, long v, char after)        /* v in decimal, then a character -> the length */
{
    char t[20];
    int n = 0, k = 0;
    do t[n++] = (char)('0' + v % 10); while (v /= 10);
    while (n) p[k++] = t[--n];
    p[k++] = after;
    return k;
}

static int setup(void)
{
    pci_t p;
    uint64_t rpa;
    uint8_t *rings = dma_alloc(2 * RING, &rpa);
    if ((long)rings < 0) return -1;
    in.ring = rings; out.ring = rings + RING;
#if defined(__x86_64__) && !defined(PI_HOST)
    nvidia();
#endif
#ifdef HAS_PI
    if (!pi_setup()) {                           /* a Pi: a monitor with sound first, else the jack */
        if (!nsink && !pi.pwm && port_find("bt") <= 0) return -1;
        msg_t q = { .w = { AUDIO_OUT } };
        output(bt_call(&q) >= 0 ? nsink + 1 : nsink ? 1 : 0);
        return 0;
    }
#endif
    for (int i = 0; nh < 2 && !pci_scan(&p, 8, 0x040300 << 8, 0xFFFF0000, i); i++) controller(&p, rpa);   /* HDA */
    for (int i = 0; nh < 2 && !pci_scan(&p, 8, 0x040100 << 8, 0xFFFF0000, i); i++)
        if ((p.id & 0xFFFF) == 0x8086) controller(&p, rpa);   /* Intel's, its DSP on (not AC'97: no memory BAR) */
    hdmi_scan(1);
    if (!ach && !nsink) printf("audiod: no codec with a speaker, headphone, line out or monitor%s\n", port_find("bt") > 0 ? ": Bluetooth only" : "");
    if (!ach && !nsink && port_find("bt") <= 0) return -1;
    in.tag = TAG_IN; in.c = ach ? ach : hc; in.sd = SD0; in.bit = 1;
    out.tag = TAG_OUT;
    msg_t q = { .w = { AUDIO_OUT } };
    output(bt_call(&q) >= 0 ? nsink + 1 : !ach);  /* headphones, else analog, else the first monitor */
    return 0;
}

int main(int argc, char **argv)
{
    (void)argc; (void)argv;
    if (setup()) { printf("audiod: no sound card\n"); return 2; }
    long port = port_create("audio"), from = 0, r = 0, r1 = 0, r2 = 0;
    for (int i = 0; i < nh; i++) if (irq_bind(hc[i].irq, port)) return 2;
#ifdef HAS_PI
    if (PI && irq_bind(pi.irq, port)) return 2;
#endif
    for (int answer = 0;; ) {
        msg_t m = { .w = { r, r1, r2 }, .rbuf = stage, .rlen = sizeof stage };
        from = answer ? ipc_reply_recv(from, port, &m) : ipc_recv(port, &m);
        answer = 0; r1 = r2 = 0;
        if (from <= 0) { if (!from) interrupt(); continue; }
        switch (m.w[0]) {
        case AUDIO_WRITE: {
            app_t *a = app_of(m.pid);
            uint32_t n = m.rlen & ~3u;               /* whole frames */
            if (!a || a->tok) { r = -EBUSY; break; }
            uint64_t t = sys_clock();
            if (t - a->used > 2000000000 || !last) { last = a; a->paused = a->key = 0; }   /* (it starts: the keys are for it) */
            a->used = t;
            if (a->key) { r1 = a->key; a->key = r = 0; break; }   /* stop, next, previous: the writer is told */
            if (a->paused) { a->tok = from; continue; }   /* (held until play) */
            if (bt) {                                /* on to btd */
                msg_t f = { .w = { AUDIO_WRITE, (uint64_t)vol }, .sbuf = stage, .slen = n };
                if ((r = bt_call(&f)) < 0 && (ANALOG || nsink)) { output(!ANALOG); r = 0; }   /* gone: back to the speakers (sent again), if any */
                break;
            }
            if (!out.c) { r = -ENOENT; break; }
            if (out.run) {                           /* late (what it goes on from has played): a little ahead */
                h = out.c;
                uint64_t now = base + (where(&out) + RING - out.hp) % RING;
                if (a->at < now + 256) a->at = (now + AHEAD) & ~3ull;
            } else if (!a->at) a->at = AHEAD;        /* (time for the next write to come) */
            uint64_t room = base + RING - a->at;
            if (n > room) n = (uint32_t)room;
            if (!n) { if (!m.rlen) { r = 0; break; } a->tok = from; continue; }   /* full: the answer waits for room */
            mix(a->at, n, a->gain);
            if (PI && out.run) pi_put(a->at, n);
            a->at += n;
            if (a->at > end) end = a->at;
            out.drain = 0;
            if (!out.run) {                          /* (to a monitor: still there? else the speakers) */
                if (sel && SCAN(0)) { output(!ANALOG); r = 0; break; }
                if (!PI) { jack(); start(&out); }
                else if (pi_start()) { printf("audiod: the sound's DMA does not run\n"); stop(&out); r = -EIO; break; }
                else out.run = 1;
            }
            r2 = (long)(a->at - base - (where(&out) + RING - out.hp) % RING);
            r = n;
            break;
        }
        case AUDIO_READ:
            if (in.tok || !ach) { r = in.tok ? -EBUSY : -ENOENT; break; }
            if (!in.run) { mic(); start(&in); }      /* (the headset's microphone if plugged in) */
            in.tok = from; in.want = m.w[1];
            if (in.n) reply_read();
            continue;
        case AUDIO_VOL:
            if (!(m.w[1] & AUDIO_ASK)) volume((int)m.w[1]);
            r = vol;
            break;
        case AUDIO_KEY: {
            int k = (int)m.w[1];
            r = 0;
            if (k == MK_VOLUP || k == MK_VOLDOWN) { volume((vol & 0xFF) + (k == MK_VOLUP ? 5 : -5)); break; }
            if (!last) break;
            last->paused = k == MK_PAUSE;
            last->key = k == MK_STOP || k == MK_NEXT || k == MK_PREV ? k : 0;
            if (!last->paused && last->tok) {        /* a held writer: goes on, or is told */
                msg_t a = { .w = { 0, (uint64_t)last->key } };
                ipc_reply(last->tok, &a);
                last->tok = last->key = 0;
            }
            break;
        }
        case AUDIO_OUT: {                        /* (scanned again: a monitor or headphones gone send the sound back to analog) */
            char names[9 + 4 * 17 + 33] = "Speakers\n", *e = names + 9;
            int k = m.w[1] & AUDIO_ASK ? -1 : (int)m.w[1];
            if (SCAN(0) && !bt) output(!ANALOG);
            for (int i = 0; i < nsink; i++) { size_t l = strlen(sink[i].name); memcpy(e, sink[i].name, l); e += l; *e++ = '\n'; }
            msg_t q = { .w = { AUDIO_OUT }, .rbuf = e, .rlen = 32 };
            int hb = bt_call(&q) >= 0;               /* Bluetooth headphones, last */
            if (hb) { e += q.rlen; *e++ = '\n'; }
            if (bt && !hb) output(!ANALOG);
            if (k == AUDIO_BT) k = hb ? nsink + 1 : 99;
            if (k > nsink + hb || (!k && !ANALOG)) { r = -EINVAL; break; }
            if (k >= 0 && k != (bt ? nsink + 1 : sel)) output(k);
            msg_t a = { .w = { (uint64_t)(bt ? nsink + 1 : sel), (uint64_t)(nsink + 1 + hb) }, .sbuf = names, .slen = (uint64_t)(e - names) };
            ipc_reply(from, &a);
            continue;
        }
        case AUDIO_APP: {
            char list[NAPP * 28], *e = list;
            uint64_t t = sys_clock();
            mk_ident_t me, it;
            r = m.w[1] ? -ESRCH : 0;
            for (app_t *a = app; a < app + NAPP; a++) {
                if (!a->pid || (!a->tok && t - a->used > 10000000000)) continue;
                if (!m.w[1]) { e += fmt(e, a->pid, ' '); e += fmt(e, a->gain, '\n'); r++; }
                else if (a->pid == (long)m.w[1]) {
                    r = sys_ident((int)m.pid, &me) || (me.uid && (sys_ident((int)a->pid, &it) || it.uid != me.uid)) ? -EPERM : 0;
                    if (!r) a->gain = m.w[2] > 100 ? 100 : (int)m.w[2];
                }
            }
            msg_t q = { .w = { (uint64_t)r }, .sbuf = list, .slen = (uint64_t)(e - list) };
            ipc_reply(from, &q);
            continue;
        }
        default: r = -ENOSYS;
        }
        answer = 1;
    }
}
