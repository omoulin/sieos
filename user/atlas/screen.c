/*
 * screen.c - Where the desktop's picture goes, and the time of day: the
 * only machine-dependent part of Atlas.
 *
 *   x86-64          started by the UEFI loader (boot/uefi): the frame buffer the
 *                   firmware set up, write-combining; on the laptop's Intel
 *                   display (igfx.c) set up again by us, any size up to the
 *                   firmware's (its pipes scale it), else at the firmware's size;
 *                   else QEMU's standard VGA (PCI 1234:1111), set to 1920 x 1080
 *                   x 32 through its "DISPI" registers; video memory, not RAM.
 *   arm64, QEMU virt  "ramfb": a frame buffer in our own memory (8 MiB), whose
 *                   address we give QEMU through its fw_cfg interface.
 *   Raspberry Pi 4  the firmware's mailbox: "allocate a 1920 x 1080 x 32
 *                   frame buffer" (in the GPU's memory, not ours).
 *   Raspberry Pi 5  the frame buffer the firmware set up and describes in the
 *                   device tree ("simple-framebuffer"), at the size it chose.
 *   QEMU's 3D card    on both, if the package "gl" is installed (card.c): first.
 *
 * Atlas draws a PW x PH picture: the size chosen in Settings
 * (/etc/display.conf; by default 1920 x 1080, the Intel display: its panel's)
 * where the screen can take any size (QEMU's VGA and ramfb, the Pi 4's
 * firmware, which scales it to the monitor, the Intel display); else the firmware's size (UEFI), or 1920 x 1080 centred in a
 * bigger fixed frame buffer (the Pi 5); a smaller one is not used. The clock: the CMOS clock (x86), the PL031 (QEMU
 * virt); the Pis have none (uptime, until the network gives the time).
 *
 * Part of SIEOS. (c) Olivier Moulin. SPDX-License-Identifier: GPL-3.0-only
 */
#include "mk.h"
#include "draw.h"
#include "atlas.h"

#if defined(__x86_64__)
static uint32_t pci(int dev, int reg) { return pci_read(dev << 11 | reg); }   /* bus 0 (SYS_PCI: shared with the drivers) */
static void dispi(int i, int v) { outw(0x1CE, i); outw(0x1CF, v); }
int igfx_init(const mk_screen_t *g);

static int plain_init(screen_t *s)
{
    /* Started by SIEOS's UEFI loader (a USB key): the screen the firmware
     * set up, at its size (2560 x 1600, 1920 x 1200...: Atlas lays out to
     * any size from 1024 x 600; above 3840 x 2400 it uses the top-left part). */
    mk_screen_t g;
    if (!sys_screen(&g) && g.width >= 1024 && g.height >= 600 && g.pitch >= g.width) {
        static uint32_t *fb;                             /* (mapped once: the Intel display resizes) */
        if (!fb) fb = map_phys(g.pa, ((uint64_t)g.pitch * g.height * 4) | MAP_WC);
        if ((long)fb <= 0) return -1;
        int r = igfx_init(&g);
        if (r >= 0) { *s = (screen_t){ fb, g.pitch, 0, 1, "Intel display" }; return r ? -1 : 0; }
        PW = g.width < 3840 ? g.width : 3840;
        PH = g.height < 2400 ? g.height : 2400;
        *s = (screen_t){ fb, g.pitch, g.format == 0, 0, "firmware screen (UEFI)" };
        return 0;
    }
    if (!PW) { PW = 1920; PH = 1080; }
    for (int d = 0; d < 32; d++) {
        if (pci(d, 0) != 0x11111234) continue;
        uint64_t bar = pci(d, 0x10) & ~0xFUL;
        dispi(4, 0);                                     /* off while changing */
        dispi(1, PW); dispi(2, PH); dispi(3, 32);        /* width, height, bits per pixel */
        dispi(6, PW); dispi(7, PH); dispi(8, 0); dispi(9, 0);   /* virtual size, offset */
        dispi(4, 0x41);                                  /* on, linear video memory */
        *s = (screen_t){ map_phys(bar, (uint64_t)PW * PH * 4), PW, 0, 1, "standard VGA" };
        return (long)s->fb > 0 ? 0 : -1;
    }
    return -1;
}

/* The CMOS clock (ports 0x70/0x71), as it keeps the time (QEMU: the host's, UTC). */
static int cmos(int r) { outb(0x70, r); return inb(0x71); }
long rtc_seconds(void)
{
    int s, m, h, b, k = 0;
    do {                                                 /* the same twice: not mid-update, and */
        while (cmos(0x0A) & 0x80) ;                      /* not disturbed by another reader */
        s = cmos(0); m = cmos(2); h = cmos(4); b = cmos(0x0B);
    } while ((s != cmos(0) || m != cmos(2) || h != cmos(4)) && ++k < 100);
    int pm = h & 0x80;
    h &= 0x7F;
    if (!(b & 4)) { s = (s & 15) + (s >> 4) * 10; m = (m & 15) + (m >> 4) * 10; h = (h & 15) + (h >> 4) * 10; }
    if (!(b & 2) && pm) h = (h % 12) + 12;               /* 12-hour mode */
    return h * 3600 + m * 60 + s;
}

#elif defined(__aarch64__)
#include "mk/fdt.h"
#include "mbox.h"

static char *dt;                                         /* the device tree (a copy) */

/* A picture of at least 1920 x 1080 at fb (pitch pixels per row): ours is
 * centred in it. */
static int use(screen_t *s, uint32_t *fb, int w, int h, int pitch, int swap, int resizable, const char *name)
{
    if ((long)fb <= 0 || w < PW || h < PH) return -1;
    *s = (screen_t){ fb + (h - PH) / 2 * pitch + (w - PW) / 2, pitch, swap, resizable, name };
    return 0;
}

/* ---- QEMU's "ramfb": the fw_cfg device ("qemu,fw-cfg-mmio") is a selector
 * register, a data register and a DMA register; files are found in its
 * directory (item 0x19), then written by DMA. All big-endian. */
static uint32_t be32(uint32_t v) { return v >> 24 | (v >> 8 & 0xFF00) | (v << 8 & 0xFF0000) | v << 24; }
static uint64_t be64(uint64_t v) { return (uint64_t)be32((uint32_t)v) << 32 | be32((uint32_t)(v >> 32)); }

static int ramfb(screen_t *s)
{
    int n = fdt_find(dt, -1, "qemu,fw-cfg-mmio");
    uint64_t a, len, pa, fbpa;
    if (n < 0 || fdt_reg(dt, n, 0, &a, &len)) return -1;
    volatile uint8_t *fc = map_phys(a, 0x18);
    if ((long)fc < 0) return -1;
    volatile uint16_t *sel = (volatile uint16_t *)(fc + 8);
    *sel = 0x1900;                                       /* the directory (0x19, big-endian) */
    uint32_t count = 0, item = 0;
    for (int i = 0; i < 4; i++) count = count << 8 | fc[0];
    for (uint32_t i = 0; i < count && !item; i++) {      /* entries: size, select, reserved, name[56] */
        uint8_t e[64];
        for (int k = 0; k < 64; k++) e[k] = fc[0];
        if (!strcmp((char *)e + 8, "etc/ramfb")) item = e[4] << 8 | e[5];
    }
    if (!item) return -1;                                /* (QEMU without "-device ramfb") */
    static uint32_t *fb;                                 /* (kept for the next size if it fits) */
    static uint64_t fbcap, fbpa0;
    if (!fb || (uint64_t)PW * PH * 4 > fbcap) { fb = dma_alloc((uint64_t)PW * PH * 4, &fbpa0); fbcap = (uint64_t)PW * PH * 4; }
    fbpa = fbpa0;
    struct { uint32_t control, length; uint64_t address; uint64_t addr; uint32_t fourcc, flags, w, h, stride; }
        __attribute__((packed)) *d = dma_alloc(4096, &pa);
    if ((long)fb <= 0 || (long)d <= 0) return -1;
    d->addr = be64(fbpa);
    d->fourcc = be32(0x34325258);                        /* "XR24": 32 bits, x r g b (ours: 0x00RRGGBB) */
    d->flags = 0;
    d->w = be32(PW); d->h = be32(PH); d->stride = be32(PW * 4);
    d->control = be32(item << 16 | 0x08 | 0x10);         /* select this item, write */
    d->length = be32(28);
    d->address = be64(pa + 16);                          /* (the configuration follows the request) */
    dma_sync(d, 64);
    *(volatile uint32_t *)(fc + 16) = be32((uint32_t)(pa >> 32));
    *(volatile uint32_t *)(fc + 20) = be32((uint32_t)pa);   /* (this half starts it) */
    for (int k = 0; k < 100000 && be32(*(volatile uint32_t *)&d->control) & ~1u; k++) { dma_sync(d, 4); sys_yield(); }
    return use(s, fb, PW, PH, PW, 0, 1, "QEMU ramfb");
}

/* ---- The Pi 4: ask the firmware for a frame buffer (mailbox tags: size,
 * virtual size, depth, pixel order, allocate, pitch). Its address is a
 * VideoCore bus address: the low 30 bits are the ARM's. */
static int pi_mailbox(screen_t *s)
{
    if (fdt_find(dt, -1, "brcm,bcm2835-mbox") < 0) return -1;
    static int had;
    if (had) { uint32_t r[] = { 7 * 4, 0, 0x48001, 0, 0, 0, 0 }; mbox_call(r, 7); }   /* a new size: the old buffer goes back */
    had = 1;
    uint32_t m[] = { 0, 0,
        0x48003, 8, 0, PW, PH,          /* physical size */
        0x48004, 8, 0, PW, PH,          /* virtual size */
        0x48005, 4, 0, 32,              /* depth */
        0x48006, 4, 0, 0,               /* pixel order: BGR in memory, i.e. our 0x00RRGGBB words */
        0x40001, 8, 0, 4096, 0,         /* allocate: alignment -> address, size */
        0x40008, 4, 0, 0,               /* pitch, bytes per row */
        0 };
    int n = sizeof m / 4;
    m[0] = n * 4;
    /* (answers: the virtual size in words 10-11, the buffer's address and
     * size in 23-24, the pitch in 28) */
    if (mbox_call(m, n) || !m[23] || m[28] < PW * 4) return -1;
    uint64_t pa = m[23] & 0x3FFFFFFF, size = m[24];
    return use(s, map_phys(pa, size | MAP_WC), m[10], m[11], m[28] / 4, 0, 1, "Raspberry Pi firmware");
}

/* ---- The Pi 5 (and any firmware that does it): the frame buffer it set up. */
static int simplefb(screen_t *s)
{
    int n = fdt_find(dt, -1, "simple-framebuffer");
    uint64_t a, len;
    if (n < 0 || fdt_reg(dt, n, 0, &a, &len)) return -1;
    const void *w = fdt_prop(dt, n, "width", 0), *h = fdt_prop(dt, n, "height", 0), *st = fdt_prop(dt, n, "stride", 0);
    const char *fmt = fdt_prop(dt, n, "format", 0);
    if (!w || !h || !st || !fmt) return -1;
    int swap = !strcmp(fmt, "a8b8g8r8") || !strcmp(fmt, "x8b8g8r8");
    if (!swap && strcmp(fmt, "a8r8g8b8") && strcmp(fmt, "x8r8g8b8")) return -1;   /* 32-bit formats only */
    PW = 1920; PH = 1080;                                /* (a fixed size: not the one chosen) */
    return use(s, map_phys(a, len | MAP_WC), fdt_be32(w), fdt_be32(h), fdt_be32(st) / 4, swap, 0, "firmware frame buffer");
}

int screen_native(int *w, int *h) { (void)w; (void)h; return 0; }
int screen_backlight(int pct) { (void)pct; return -1; }
int screen_wake(void) { return -1; }
void screen_blank(int off) { (void)off; }
int screen_hpd(void) { return -1; }
void screen_plug(void) { }

static int plain_init(screen_t *s)
{
    if (!PW) { PW = 1920; PH = 1080; }
    long size = dt ? 1 : sys_fdt(0, 0);                 /* (the device tree: read once) */
    if (!dt && (size <= 0 || !(dt = malloc(size)) || sys_fdt(dt, size) != size)) { free(dt); dt = 0; return -1; }
    return simplefb(s) && pi_mailbox(s) && ramfb(s) ? -1 : 0;
}

/* The PL031 real-time clock (QEMU's virt): seconds since 1970. */
long rtc_seconds(void)
{
    int n = dt ? fdt_find(dt, -1, "arm,pl031") : -1;
    uint64_t a, len;
    if (n < 0 || fdt_reg(dt, n, 0, &a, &len)) return -1;
    volatile uint32_t *r = map_phys(a, 0x1000);
    return (long)r < 0 ? -1 : (long)(*r % 86400);
}
#endif

int screen_init(screen_t *s)
{
    int any = !PW;
    if (any) { PW = 1920; PH = 1080; }
    if (!card_init()) { *s = (screen_t){ 0, PW, 0, 1, "3D card" }; return 0; }
    if (any) PW = PH = 0;
    return plain_init(s);
}
