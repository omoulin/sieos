/*
 * test.c - The Raspberry Pis' sound (user/audiod/pi.c) on the host: the whole
 * of audiod.c runs here, on the boards' own device trees, against a played
 * Pi: its DMA engine (the control blocks followed, one word a sample taken at
 * 48 kHz, an interrupt at each period), its registers (memory), its firmware
 * (displays, their EDIDs). Programs write tones; every word that reaches a
 * monitor or the jack is checked: the S/PDIF blocks of 192 unbroken (over the
 * ring's ends too), parity, channel status, and the sound itself, sample by
 * sample, at the volume.
 *
 * What it cannot say: that the real hardware wants what Linux's drivers give
 * it, as copied here (docs/raspberrypi.md, the checks on a board).
 *
 * Usage: pisound-test bcm2711-rpi-4-b.dtb bcm2712-rpi-5-b.dtb
 *
 * Part of SIEOS. (c) Olivier Moulin. SPDX-License-Identifier: GPL-3.0-only
 */
#define PI_HOST 1
#define main audiod_main
#include "../../user/audiod/audiod.c"
#undef main
#include <math.h>
#include <setjmp.h>

static int bad;
#define CHECK(c, ...) do { if (!(c)) { printf("FAIL: " __VA_ARGS__); printf("\n"); bad++; } } while (0)

/* ---- The machine: registers are memory, by physical page. */
static struct { uint64_t pa; char *p; } page[64];
static int npage, displays, lit, dvi, edid, dead, qemu;
static uint64_t now_ns, frac;
static char *dtb; static long dtbn;
static char *dmamem; static size_t dman; static uint64_t dmapa = 0x10000000;
static uint32_t *cap; static uint64_t capto[2]; static size_t ncap, starts[8]; static int nstart;   /* the words taken; where the DMA was started */
static dcb_t *cb; static uint32_t off; static int irqs;

static volatile uint32_t *reg(uint64_t pa)
{
    for (int i = 0; i < npage; i++) if (page[i].pa == (pa & ~0xFFFull)) return (volatile uint32_t *)(page[i].p + (pa & 0xFFF));
    page[npage].pa = pa & ~0xFFFull; page[npage].p = calloc(1, 4096);
    return (volatile uint32_t *)(page[npage++].p + (pa & 0xFFF));
}
void *map_phys(uint64_t pa, size_t n)            /* (the parts used are within a page) */
{
    CHECK(n <= 0x2000, "a block of %zx bytes mapped", n);
    return (void *)reg(pa);
}
void *dma_alloc(size_t n, uint64_t *pa)
{
    n = ((n & ~DMA_LOW) + 4095) & ~4095ul;
    if (!dmamem) dmamem = aligned_alloc(4096, 4 << 20), memset(dmamem, 0, 4 << 20);
    *pa = dmapa + dman; dman += n;
    return dmamem + dman - n;
}
void dma_sync(volatile void *p, size_t n) { CHECK((char *)p >= dmamem && (char *)p + n <= dmamem + dman, "synced outside DMA memory"); }
static uint64_t chan(void) { return pi.pi5 ? 0x1000010600 : 0xFE007C00; }
static uint64_t hd(void) { return pi.pi5 ? 0x107C720000 : 0xFEF20000; }
static uint64_t core(int p) { return pi.pi5 ? (p ? 0x107C706400 : 0x107C701400) + 8 : p ? 0xFEF05700 : 0xFEF00700; }

static void run(uint64_t ns)                     /* time passes: the DMA takes its words */
{
    now_ns += ns;
    volatile uint32_t *c = reg(chan());
    frac += ns * 96;                             /* (words, in millionths) */
    for (; frac >= 1000000; frac -= 1000000) {
        if (dead || !(c[0] & 1)) { cb = 0; continue; }
        if (!cb) { uint64_t a = (uint64_t)c[1] << 5; CHECK(a >= dmapa && a < dmapa + dman, "control block at %lx", a); cb = (dcb_t *)(dmamem + (a - dmapa)); off = 0; if (nstart < 8) starts[nstart++] = ncap; }
        uint64_t s = cb->src | (uint64_t)(cb->srci & 0xFF) << 32, to = cb->dst | (uint64_t)(cb->dsti & 0xFF) << 32;
        CHECK(cb->srci & 1 << 12 && !(cb->dsti & 1 << 12) && cb->ti & 1 << 15, "increments, or not paced");
        if (!ncap) { capto[0] = to; capto[1] = cb->ti >> 9 & 31; }
        CHECK(to == capto[0], "the words change place");
        if (ncap < 48000 * 2 * 20) memcpy(&cap[ncap++], dmamem + (s + off - dmapa), 4);
        off += 4;
        c[5] = (uint32_t)s + off;
        if (off >= cb->len) { off = 0; if (cb->ti & 1) c[0] |= 4; cb = (dcb_t *)(dmamem + (((uint64_t)cb->next << 5) - dmapa)); }
    }
}
long sys_clock(void) { run(1000); return (long)now_ns; }
long sys_sleep(uint64_t ns) { run(ns); return 0; }
long sys_yield(void) { return 0; }
long sys_ident(int pid, mk_ident_t *id) { (void)pid; memset(id, 0, sizeof *id); return 0; }
long sys_fdt(void *b, size_t n) { if (b) memcpy(b, dtb, n < (size_t)dtbn ? n : (size_t)dtbn); return dtbn; }
long port_create(const char *name) { (void)name; return 7; }
long port_find(const char *name) { (void)name; return -ENOENT; }
long irq_bind(int irq, long port) { (void)port; CHECK(irq == (IRQ_LEVEL | (pi.pi5 ? 0x56 : 0x5A)), "interrupt line %x", irq); return 0; }
long irq_ack(int irq) { (void)irq; irqs++; return 0; }
long ipc_call(long port, msg_t *m) { (void)port; (void)m; return -ENOENT; }

int mbox_call(uint32_t *b, int n)
{
    (void)n;
    if (b[2] == 1) { b[5] = qemu ? 346337 : 1700000000; return 0; }
    if (b[2] == 0x00040013) { b[5] = (uint32_t)displays; return 0; }
    if (b[2] != 0x00030023) return -1;
    if (!edid) return -1;                        /* (an old firmware) */
    uint8_t *e = (uint8_t *)(b + 7);
    memset(e, 0, 128);
    if (!b[5]) {
        memset(e + 1, 255, 6); e[126] = 1;
        memcpy(e + 54, "\0\0\0\xFC\0" "Telly 4K\n    ", 18);
    } else { e[0] = 2; e[1] = 3; e[2] = 4; e[3] = edid == 2 ? 0 : 0x40; }   /* (2: a monitor without sound) */
    return 0;
}

/* ---- The programs: each writes a tone, as fast as audiod takes it. */
typedef struct { long len, done, pending, from; int f; } prog_t;
static prog_t pr[3];
static int step, volat, vol2, asked;
static char outs[256]; static long cursel;
static jmp_buf over;
static int tone(int f, long n, int c) { return (int)(9000 * sin(2 * M_PI * (c ? f * 1.5 : f) * (double)n / 48000)); }

long ipc_recv(long port, msg_t *m)
{
    (void)port;
    volatile uint32_t *c = reg(chan());
    c[0] &= ~4u;                                 /* (its interrupt acknowledged: writing 1 clears it) */
    if (asked == 1) { asked = 2; m->w[0] = AUDIO_OUT; m->w[1] = AUDIO_ASK; return 100; }
    for (int i = 0; i < 5000; i++) {
        if (c[0] & 4) return 0;
        if (volat && now_ns >= (uint64_t)volat * 1000000) { volat = 0; m->w[0] = AUDIO_VOL; m->w[1] = (uint64_t)vol2; return 101; }
        for (prog_t *p = pr; p < pr + 3; p++) {
            if (p->pending || p->done >= p->len || now_ns < (uint64_t)p->from * 1000000) continue;
            long k = p->len - p->done < 5000 ? p->len - p->done : 5000;
            int16_t *s = m->rbuf;
            for (long j = 0; j < k; j++) for (int ch = 0; ch < 2; ch++) s[2 * j + ch] = (int16_t)tone(p->f, p->done + j, ch);
            m->w[0] = AUDIO_WRITE; m->rlen = (uint64_t)k * 4; m->pid = (int)(p - pr) + 50;
            p->pending = 1;
            return p - pr + 1;
        }
        run(1000000);
    }
    longjmp(over, 1);                            /* 5 s without anything: done */
}
long ipc_reply(long tok, msg_t *m)
{
    if (tok == 100) { memcpy(outs, m->sbuf, m->slen); outs[m->slen] = 0; cursel = (long)m->w[0]; }
    if (tok < 1 || tok > 3) return 0;
    prog_t *p = &pr[tok - 1];
    p->pending = 0;
    if ((long)m->w[0] < 0) { step = (int)m->w[0]; p->done = p->len; } else p->done += (long)m->w[0] / 4;
    return 0;
}

static void reset(void)
{
    for (int i = 0; i < npage; i++) free(page[i].p);
    npage = 0; dman = 0; if (dmamem) memset(dmamem, 0, 4 << 20);
    memset(&pi, 0, sizeof pi); memset(&out, 0, sizeof out); memset(&in, 0, sizeof in); memset(app, 0, sizeof app); memset(pr, 0, sizeof pr);
    last = 0; base = end = 0; nsink = sel = 0; vol = 80; bt = 0; nh = 0; ach = 0; ncap = 0; nstart = 0; now_ns = frac = 0; cb = 0; irqs = 0; step = 0; volat = 0; asked = 1;
    dead = dvi = qemu = 0; edid = 1; displays = 1; lit = 1; outs[0] = 0;
}
static void load(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f) { printf("pisound-test: no %s\n", path); exit(2); }
    free(dtb); dtb = malloc(1 << 20); dtbn = (long)fread(dtb, 1, 1 << 20, f); fclose(f);
}
static void go(int five)
{
    pi.pi5 = five;
    for (int p = 0; p < 2; p++) if (lit >> p & 1) { reg(hd() + 0x44 + 4 * (unsigned)p)[0] = 1u << 31; reg(core(p) + 0xE0)[0] = !dvi; }
    if (!setjmp(over)) { int r = audiod_main(0, 0); step = r ? r : 99; }
}

/* What reached a monitor: whole blocks, parity, status -> the samples. */
static int16_t *got;
static void spdif(void)
{
    int errs = 0, k = 0;
    for (size_t i = 0; i < ncap; i++) {
        while (k + 1 < nstart && i >= starts[k + 1]) k++;   /* (a start begins a block) */
        uint32_t w = cap[i];
        int f = (int)((i - starts[k]) / 2 % 192), c = (int)i & 1;
        uint32_t st = f < 32 ? 0x02008204u >> f & 1 : 0;
        errs += __builtin_parity(w >> 4) || (w & 15) != (c ? 4u : f ? 2u : 8u) || (w >> 30 & 1) != st || (w & 0xFF0) || w >> 28 & 3;
        got[i] = (int16_t)(w >> 12);
    }
    CHECK(!errs, "%d S/PDIF words are wrong", errs);
}
static void jackwords(void)
{
    for (size_t i = 0; i < ncap; i++) { CHECK(cap[i] < 2604, "a PWM word of %u", cap[i]); got[i ^ 1] = (int16_t)((int)((cap[i] * 65536ull + 32768) / 2604) - 32768); }
}
/* got holds p's whole tone from frame `at` on, at volume v (from frame w on, v2), give or take e. */
static void sounds(const prog_t *p, long at, int v, long w, int v2, int e, const char *what)
{
    long wrong = 0, first = -1, sw = -1;
    for (long i = 0; i < p->len; i++)
        for (int c = 0; c < 2; c++) {
            int s = tone(p->f, i, c), g = got[2 * (at + i) + c];
            if (sw < 0 && w && abs(g - s * v / 100) > e && abs(g - s * v2 / 100) <= e) sw = i;
            if (abs(g - s * (sw >= 0 ? v2 : v) / 100) > e) { wrong++; if (first < 0) first = i; }
        }
    CHECK(!wrong, "%s: %ld samples of %ld wrong, the first at %ld", what, wrong, 2 * p->len, first);
    if (w) CHECK(sw > 0 && labs(sw - w) < 4800, "%s: the volume changed at %ld, not near %ld", what, sw, w);
}

int main(int argc, char **argv)
{
    if (argc < 3) return 2;
    cap = malloc(48000 * 2 * 20 * 4); got = calloc(48000 * 2 * 22, 2);
    for (int five = 0; five < 2; five++) {
        load(argv[1 + five]);
        for (int port = 0; port < 2; port++) {   /* a monitor on either port; the volume changed on the way */
            char what[40]; sprintf(what, "Pi %d, HDMI %d", 4 + five, port);
            reset(); lit = 1 << port;
            pr[0] = (prog_t){ .len = 3 * 48000 + 123, .f = 1000 }; volat = 1500; vol2 = 40;
            go(five);
            CHECK(!step, "%s: ended with %d", what, step);
            CHECK(strstr(outs, "Telly 4K\n") && cursel == 1, "%s: outputs %s, playing %ld", what, outs, cursel);
            CHECK(capto[0] == (five ? 0x107C72001Cul : 0x47EF2001Cul) + 0x20u * (unsigned)port && capto[1] == (port ? 17u : 10u), "%s: words to %lx, request %lu", what, capto[0], capto[1]);
            CHECK(ncap > 3 * 96000 && ncap < 4 * 96000, "%s: %zu words", what, ncap);
            spdif();
            sounds(&pr[0], AHEAD / 4, 80, 1500 * 48, 40, 0, what);
            volatile uint32_t *r = reg(core(port)), *m = reg(hd() + 0x20u * (unsigned)port), *k = reg(five ? (port ? 0x107C708890 : 0x107C703890) : port ? 0xFEF06B90 : 0xFEF01B90);
            CHECK(r[0xC8 / 4] == (1 << 24 | 6144) && m[0x20 / 4] == 2250 << 8 && m[0x18 / 4] == 0x20900, "%s: its clocks", what);
            CHECK(k[0] == 0x0A0184 && k[1] == 0x170 && !((0x84 + 1 + 10 + 0x70 + 1) & 0xFF), "%s: the infoframe", what);
            CHECK(!(reg(chan())[0] & 1) && !(r[0xBC / 4] & 16), "%s: still running at the end", what);
            for (int q = 0; q < 2; q++) CHECK(q == port || !reg(hd() + 0x20u * (unsigned)q)[0x10 / 4], "%s: the other port touched", what);
            if (!bad) printf("ok: %s: 3 s of sound, %d blocks of 192 unbroken, %d interrupts\n", what, (int)(ncap / 384), irqs);
        }
        /* two programs at once, the second starting later; then a pause, and again */
        reset(); pr[0] = (prog_t){ .len = 96000, .f = 500 }; pr[1] = (prog_t){ .len = 24000, .f = 2000, .from = 600 }; pr[2] = (prog_t){ .len = 30000, .f = 800, .from = 4000 };
        go(five); spdif();
        long b = -1, wrong = 0, again = -1;
        for (long i = 20000; b < 0 && i < 60000; i++) if (got[2 * i] != tone(500, i - AHEAD / 4, 0) * 80 / 100) b = i - 1;
        for (long i = 0; b >= 0 && i < 24000; i++) { int v = tone(500, b + i - AHEAD / 4, 0) + tone(2000, i, 0); wrong += got[2 * (b + i)] != v * 80 / 100; }
        CHECK(nstart == 2, "%d starts", nstart);
        CHECK(b > 0 && !wrong, "two programs: the second from %ld, %ld samples wrong", b, wrong);
        for (long i = 99000; again < 0 && i < (long)ncap / 2; i++) if (got[2 * i]) again = i - 1;
        if (again > 0) sounds(&pr[2], again, 80, 0, 0, 0, "played again after a silence"); else CHECK(0, "nothing played again");
        /* a DVI monitor, one without sound, none at all: the Pi 4's jack; the Pi 5 has no output then */
        for (int k = 0; k < 3; k++) {
            reset(); if (k == 0) dvi = 1; else if (k == 1) edid = 2; else displays = 0;
            pr[0] = (prog_t){ .len = 48000, .f = 440 };
            go(five);
            if (five) { CHECK(step == 2 && !ncap, "Pi 5 without sound: %d", step); continue; }
            CHECK(capto[0] == 0x47E20C818 && capto[1] == 1 && !cursel && !step, "jack: words to %lx, request %lu", capto[0], capto[1]);
            jackwords(); sounds(&pr[0], AHEAD / 4, 80, 0, 0, 26, "Pi 4, the jack");
            CHECK((reg(0xFE200010)[0] & 63) == 044 && reg(0xFE1010A4)[0] == (0x5Au << 24 | 6 << 12) && reg(0xFE1010A0)[0] == (0x5Au << 24 | 22)
                  && reg(0xFE20C810)[0] == 2604 && reg(0xFE20C820)[0] == 2604 && (reg(0xFE20C800)[0] & 0x2121) == 0x2121, "jack: its pins, clock, PWM");
        }
        if (!bad) printf("ok: Pi %d: two programs mixed, silence and again, %s\n", 4 + five, five ? "no monitor with sound: no output" : "no monitor with sound: the jack");
        /* an old firmware without the EDID call: the monitor is taken to have sound; a DMA that does not move: said, not waited for */
        reset(); edid = 0; pr[0] = (prog_t){ .len = 4800, .f = 440 }; go(five);
        CHECK(strstr(outs, "HDMI monitor\n") && cursel == 1, "no EDID: outputs %s", outs);
        reset(); dead = 1; pr[0] = (prog_t){ .len = 4800, .f = 440 }; go(five);
        CHECK(step == -EIO, "a dead DMA: %d", step);
        reset(); qemu = 1; go(five);             /* QEMU's board: none of it touched, no sound card */
        CHECK(step == 2 && !pi.hd && !pi.dma, "QEMU's board: %d", step);
    }
    printf(bad ? "FAIL\n" : "PASS\n");
    return bad != 0;
}
