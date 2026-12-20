/*
 * pi.c - audiod on the Raspberry Pi 4 and 5 (included by audiod.c, arm64
 * only; and by tests/pisound, which plays the hardware).
 *
 *   HDMI  (Pi 4 and 5, either port) the monitor the firmware lit, when it
 *         lit it as HDMI (not DVI) and its EDID, asked of the firmware, says
 *         it has sound. The port's sound input (MAI) takes one 32-bit word a
 *         sample, an S/PDIF (IEC 60958) subframe: preamble, 16 bits of sound,
 *         a channel status bit, parity; blocks of 192 frames. It sends them
 *         with N = 6144 (48 kHz), the CTS measured by the port, and an audio
 *         infoframe (2 channels).
 *   Jack  (Pi 4) the headphone jack: PWM1 on GPIO 40 (right) and 41 (left),
 *         its clock 125 MHz (PLLD / 6), 2604 steps a sample: 48.003 kHz, 11 bits.
 *
 * Either way one of the SoC's 40-bit DMA channels (the one the device tree
 * gives HDMI) loops over a ring of words, paced by the device, an interrupt
 * at each of its 8 periods. audiod mixes in its 16-bit ring, as for HDA; what
 * changed there is then turned into words (pi_put), at the volume: the
 * hardware has none. A word depends on its place (the blocks of 192 do not
 * divide the ring), so silence is written again each time round.
 *
 * The registers: Linux's vc4_hdmi.c, bcm2835-dma.c, pwm-bcm2835.c; the PWM
 * also the BCM2711's datasheet. Not yet run on a board (docs/raspberrypi.md).
 *
 * Part of SIEOS. (c) Olivier Moulin. SPDX-License-Identifier: GPL-3.0-only
 */
#include "mk/fdt.h"
#include "mbox.h"

enum { D_CS = 0, D_CB = 1, D_DEBUG = 3, D_SRC = 5 };               /* a DMA channel's registers (words) */
#define D_GO (1u | 3u << 8 | 10u << 16 | 15u << 20)                 /* active, protection, its priority, and when nearly late */
enum { M_CTL = 0x10 / 4, M_THR = 0x14 / 4, M_FMT = 0x18 / 4, M_DATA = 0x1C / 4, M_SMP = 0x20 / 4, VID_CTL = 0x44 / 4 };   /* the HD block; port 1: M_ + 8, VID_CTL + 1 */
enum { H_MAP = 0x9C / 4, H_MAI = 0xA0 / 4, H_AUDIO = 0xB8 / 4, H_PKTS = 0xBC / 4, H_SENT = 0xC4 / 4, H_CRP = 0xC8 / 4, H_SCHED = 0xE0 / 4 };   /* a port (the Pi 5's: + 2) */
enum { P_CTL = 0, P_DMAC = 2, P_RNG1 = 4, P_FIFO = 6, P_RNG2 = 8 };  /* the PWM */
#define STEPS 2604

typedef struct { uint32_t ti, src, srci, dst, dsti, len, next, zero; } dcb_t;   /* what the DMA does next */
static struct {
    int on, pi5, d0, irq, ready;                 /* a Pi; a BCM2712 D0; the DMA's line; the jack's PWM set up */
    volatile uint32_t *dma, *hd, *port[2], *pkt[2], *pwm, *gpio, *cm;
    uint64_t fifo[3];                            /* where words go: the two ports, the jack (the DMA's addresses) */
    uint32_t *ring;
    dcb_t *cb;
    uint64_t ringb, cbb;                         /* (the DMA's addresses) */
} pi;

static volatile uint32_t *pi_map(const void *f, int node, int i, uint64_t *pa)
{
    uint64_t a, n;
    if (node < 0 || fdt_reg(f, node, i, &a, &n)) return 0;
    if (pa) *pa = a;
    char *p = map_phys(a & ~0xFFFull, ((a & 0xFFF) + n + 0xFFF) & ~0xFFFull);
    return (long)p < 0 ? 0 : (volatile uint32_t *)(p + (a & 0xFFF));
}

/* A 16-bit sample as an S/PDIF subframe: channel c of frame f of its block.
 * The channel status: consumer, PCM, copying allowed, original, 48 kHz. */
static uint32_t pi_sub(int s, int c, unsigned f)
{
    uint32_t d = ((uint32_t)s & 0xFFFF) << 12 | (f < 32 ? 0x02008204u >> f & 1 : 0) << 30, p = d >> 4;
    p ^= p >> 16; p ^= p >> 8; p ^= p >> 4; p ^= p >> 2; p ^= p >> 1;
    return d | (p & 1) << 31 | (c ? 4 : f ? 2 : 8);
}

/* n bytes of audiod's ring from place at on: into the words the DMA reads. */
static void pi_put(uint64_t at, uint32_t n)
{
    const int16_t *s = (const int16_t *)out.ring;
    int g = vol & AUDIO_MUTE ? 0 : vol & 0xFF;
    uint32_t i = at % RING / 2, from = i, e = n / 2;
    unsigned f = at / 4 % 192;
    for (uint32_t k = 0; k < e; k += 2, i = (i + 2) % (RING / 2), f = f == 191 ? 0 : f + 1)
        for (int c = 0; c < 2; c++) {
            int v = s[i + c] * g / 100;
            if (sel) pi.ring[i + c] = pi_sub(v, c, f);
            else pi.ring[i + !c] = (uint32_t)(v + 32768) * STEPS >> 16;
        }
    uint32_t a = e < RING / 2 - from ? e : RING / 2 - from;
    dma_sync(pi.ring + from, a * 4);
    if (e > a) dma_sync(pi.ring, (e - a) * 4);
}

static uint32_t pi_where(void) { return (pi.dma[D_SRC] - (uint32_t)pi.ringb) / 2; }   /* (as HDA's LPIB, in audiod's bytes) */

static void pi_packet(volatile uint32_t *r, int port, int on)   /* the audio infoframe: stopped, or written and sent at each frame */
{
    r[H_PKTS] = (r[H_PKTS] | 1u << 16) & ~(1u << 4);
    for (long end = sys_clock() + 100000000; r[H_SENT] & 1u << 4 && sys_clock() < end; ) sys_sleep(1000000);
    if (!on) return;
    volatile uint32_t *p = pi.pkt[port] + 4 * 0x24 / 4;
    p[0] = 0x0A0184; p[1] = 0x0170;              /* type, version, length; checksum, 2 channels */
    for (int i = 2; i < 9; i++) p[i] = 0;
    r[H_PKTS] = r[H_PKTS] | 1u << 4;
}

static void pi_stop(void)
{
    pi.dma[D_CS] = pi.dma[D_CS] & ~1u;
    for (int i = 0; i < 1000 && pi.dma[D_CS] & 1u << 25; i++) sys_yield();   /* (what it has started) */
    pi.dma[D_CS] = 3u << 8;
    pi.dma[D_DEBUG] = pi.dma[D_DEBUG] | 1u << 23;   /* reset */
    if (!sel) return;                            /* (the jack holds its last level: silence) */
    int p = cur.nid;
    volatile uint32_t *m = pi.hd + 8 * p;
    pi_packet(pi.port[p], p, 0);
    m[M_CTL] = 1; m[M_CTL] = 2; m[M_CTL] = 1 << 9;   /* reset, its error, flush */
}

static void pi_jack(void)                        /* the PWM, once */
{
    if (pi.ready++) return;
    pi.gpio[4] = (pi.gpio[4] & ~63u) | 4 | 4 << 3;   /* GPIO 40, 41: ALT0 */
    volatile uint32_t *ctl = pi.cm + 0xA0 / 4, *div = ctl + 1;
    *ctl = 0x5Au << 24 | 6;                      /* its clock off, then PLLD (750 MHz) / 6 */
    for (int i = 0; i < 100 && *ctl & 1 << 7; i++) sys_sleep(1000000);
    *div = 0x5Au << 24 | 6 << 12;
    *ctl = 0x5Au << 24 | 6;
    *ctl = 0x5Au << 24 | 6 | 1 << 4;
    pi.pwm[P_RNG1] = pi.pwm[P_RNG2] = STEPS;
    pi.pwm[P_DMAC] = 1u << 31 | 7 << 8 | 7;
    pi.pwm[P_CTL] = 0x2525 | 1 << 6;             /* both channels on, from the FIFO, the last word held; the FIFO emptied */
}

static void pi_hdmi(int p)                       /* a port's sound input, to 48 kHz, 2 channels of PCM */
{
    volatile uint32_t *m = pi.hd + 8 * p, *r = pi.port[p];
    m[M_CTL] = 1 | 2 | 4 | 1 << 9 | 1 << 15;     /* reset, flush, the errors cleared */
    m[M_SMP] = 108000000 / 48000 << 8;           /* its clock: 108 MHz */
    m[M_CTL] = 2 << 4 | 1 << 12 | 1 << 13 | 1 << 3;   /* 2 channels, whole samples, aligned, on */
    m[M_FMT] = 2 << 16 | 9 << 8;                 /* PCM, 48 kHz */
    m[M_THR] = pi.d0 ? 0x10 << 23 | 0x10 << 15 | 0x1C << 7 | 0x1C : 0x10 << 24 | 0x10 << 16 | 0x1C << 8 | 0x1C;
    r[H_MAI] = 1 << 27 | 1 << 26 | 3;
    r[H_MAP] = 1 << 4;
    r[H_AUDIO] = 1 << 29 | 1 << 24 | 8 << 10 | 3;   /* (a block starts at preamble 8) */
    r[H_CRP] = 1 << 24 | 6144;
    pi_packet(r, p, 1);
}

/* The output stream starts (what is mixed so far is in audiod's ring). -1:
 * the DMA does not move. */
static int pi_start(void)
{
    uint64_t to = pi.fifo[sel ? cur.nid : 2];
    uint32_t dreq = sel ? cur.nid ? 17 : 10 : 1;
    for (int i = 0; i < RING / PER; i++) {
        uint64_t a = pi.ringb + (uint64_t)i * 2 * PER, n = pi.cbb + (uint64_t)((i + 1) % (RING / PER)) * sizeof(dcb_t);
        pi.cb[i] = (dcb_t){ .ti = 1 | 1 << 2 | dreq << 9 | 1 << 15,   /* interrupt, writes acknowledged, paced by the device */
            .src = (uint32_t)a, .srci = (uint32_t)(a >> 32) | 3 << 8 | 1 << 12 | 2 << 13,   /* bursts of 4, moving on, 128 bits wide */
            .dst = (uint32_t)to, .dsti = (uint32_t)(to >> 32) | 3 << 8, .len = 2 * PER, .next = (uint32_t)(n >> 5) };
    }
    dma_sync(pi.cb, RING / PER * sizeof(dcb_t));
    pi_put(0, RING);
    if (sel) pi_hdmi(cur.nid); else pi_jack();
    pi.dma[D_CB] = (uint32_t)(pi.cbb >> 5);
    dma_wmb();
    pi.dma[D_CS] = D_GO;
    uint32_t was = pi.dma[D_SRC];
    for (int i = 0; i < 20; i++) {
        sys_sleep(1000000);
        uint32_t w = pi.dma[D_SRC];
        if (w != was && pi_where() < RING) return 0;
    }
    pi_stop();
    return -1;
}

static int pi_interrupt(void)                    /* a period ended? */
{
    if (!(pi.dma[D_CS] & 1 << 2)) return 0;
    pi.dma[D_CS] = D_GO | 1 << 2;
    return 1;
}

/* The monitors with sound, as sinks (nid: the port; asked again each time)
 * -> 1 if the one playing is gone. */
static int pi_scan(int log)
{
    int k = 0, lit = 0, was = cur.nid;
    uint32_t __attribute__((aligned(16))) m[42] = { 7 * 4, 0, 0x00040013, 4, 0, 1, 0 };   /* how many displays */
    nsink = 0;
    if (!mbox_call(m, 7) && !m[5]) return sel && !(sel = 0);
    for (int p = 0; p < 2 && pi.hd; p++) {
        uint8_t e[256], eld[ELD_MAX];
        int got = 1;
        if (!pi.port[p] || !pi.pkt[p] || !(pi.hd[VID_CTL + p] >> 31)) continue;   /* (not lit) */
        for (int b = 0; b < 2; b++) {            /* its EDID: the first two blocks */
            memset(m, 0, sizeof m);
            m[0] = 40 * 4; m[2] = 0x00030023; m[3] = 136; m[5] = (uint32_t)b; m[6] = (uint32_t)lit;
            if (mbox_call(m, 40)) got = 0;
            memcpy(e + 128 * b, m + 7, 128);
        }
        lit++;
        if (!(pi.port[p][H_SCHED] & 1)) continue;   /* DVI: no sound */
        sink_t s = { .nid = (uint8_t)p, .name = "HDMI monitor" };
        static const uint8_t magic[8] = { 0, 255, 255, 255, 255, 255, 255, 0 };
        if (got && !memcmp(e, magic, 8)) {
            char name[17];
            if (!eld_build(e, 0, eld)) continue;
            if (!eld_name(eld, ELD_MAX, name) && name[0]) memcpy(s.name, name, 17);
        }
        if (log) printf("audiod: HDMI port %d: %s\n", p, s.name);
        sink[nsink++] = s;
        if (sel && was == p) k = nsink;
    }
    return sel && !(sel = k);
}

/* A Pi's device tree -> its outputs found (pi.on), 0; -1: not a Pi. */
static int pi_setup(void)
{
    static const char *const hdmi[2][2] = { { "brcm,bcm2711-hdmi0", "brcm,bcm2711-hdmi1" }, { "brcm,bcm2712-hdmi0", "brcm,bcm2712-hdmi1" } };
    long size = sys_fdt(0, 0);
    char *f = size > 0 ? malloc((size_t)size) : 0;
    uint64_t pa, at;
    int r = -1, dn, flags, len;
    if (!f || sys_fdt(f, (size_t)size) != size) goto end;
    uint32_t __attribute__((aligned(16))) m[7] = { 7 * 4, 0, 0x00000001, 4, 0, 0, 0 };   /* the firmware's date (Unix time) */
    if (mbox_call(m, 7) || m[5] < 1500000000) goto end;   /* (QEMU's raspi4b gives a small number: these blocks are not there, a read faults) */
    pi.pi5 = fdt_find(f, -1, "brcm,bcm2712") >= 0;
    pi.d0 = fdt_find(f, -1, "brcm,bcm2712d0-pinctrl") >= 0;
    const void *v = fdt_prop(f, fdt_find(f, -1, hdmi[pi.pi5][0]), "dmas", &len);
    if (!v || len < 4 || (dn = fdt_phandle(f, fdt_be32(v))) < 0 || !(pi.dma = pi_map(f, dn, 0, &pa))) goto end;
    v = fdt_prop(f, dn, "brcm,dma-channel-mask", &len);
    int first = pa >> 8 & 15, ch = first;        /* (the first channel of this block) */
    for (uint32_t mask = v ? fdt_be32(v) : ~0u; ch < 16 && !(mask >> ch & 1); ) ch++;
    if (ch > 15 || fdt_spi(f, dn, ch - first, &pi.irq, &flags)) goto end;
    pi.dma += (ch - first) * 0x100 / 4;
    for (int p = 0; p < 2; p++) {
        int n = fdt_find(f, -1, hdmi[pi.pi5][p]);
        if ((pi.port[p] = pi_map(f, n, 0, 0)) && pi.pi5) pi.port[p] += 2;   /* (the Pi 5's registers: 8 bytes on) */
        pi.pkt[p] = pi_map(f, n, 4, 0);
        if ((pi.hd = pi_map(f, n, 8, &at))) fdt_bus_addr(f, dn, at + 4 * M_DATA + 0x20 * (unsigned)p, &pi.fifo[p]);
    }
    if (!pi.pi5) {                               /* the jack: PWM1 is the second of that name */
        for (int n = -1; (n = fdt_find(f, n, "brcm,bcm2835-pwm")) >= 0; )
            if (!fdt_reg(f, n, 0, &at, &pa) && (at & 0xFFF) == 0x800) { pi.pwm = pi_map(f, n, 0, 0); fdt_bus_addr(f, dn, at + 4 * P_FIFO, &pi.fifo[2]); }
        pi.gpio = pi_map(f, fdt_find(f, -1, "brcm,bcm2711-gpio"), 0, 0);
        pi.cm = pi_map(f, fdt_find(f, -1, "brcm,bcm2711-cprman"), 0, 0);
        if (!pi.gpio || !pi.cm) pi.pwm = 0;
    }
    pi.ring = dma_alloc((2 * RING + 4096) | DMA_LOW, &pa);
    if ((long)pi.ring < 0 || fdt_bus_addr(f, dn, pa, &pi.ringb)) goto end;
    pi.cb = (dcb_t *)(pi.ring + RING / 2); pi.cbb = pi.ringb + 2 * RING;
    pi.irq |= IRQ_LEVEL;
    pi.on = 1; r = 0;
    pi_scan(1);
    printf("audiod: Raspberry Pi %d, DMA channel %d: %s%d monitors with sound\n", pi.pi5 ? 5 : 4, ch, pi.pwm ? "the headphone jack, " : "", nsink);
end:
    free(f);
    return r;
}
