/*
 * glwin.c - OpenGL ES in a window of the desktop (glwin.h, docs/gl.md).
 * Mesa draws into an off-screen surface of the window's size; each picture
 * then goes to one of two textures atlas has the card show, when it has the
 * screen (ATLAS_WIN_CARD); else it is read back into the shared memory
 * atlas shows. A thread waits
 * for the window's events.
 *
 * Part of SIEOS. (c) Olivier Moulin. SPDX-License-Identifier: GPL-3.0-only
 */
#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/random.h>
#include <unistd.h>
#include <EGL/egl.h>
#include <GLES2/gl2.h>
#include <GLES2/gl2ext.h>
#include <sieos/sieos.h>
#include <mk/gpu3d.h>
#include "glwin.h"

#define NEV 256
static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t cv = PTHREAD_COND_INITIALIZER;
static atlas_event_t ev[NEV];                     /* (under mu, as the next line) */
static unsigned er, ew;
static int want_w, want_h, closed;
static long win = -1;
static uint32_t *px, *row;
static int pw, ph;
static size_t psize;
static int asked, oncard;                                /* the desktop is on the 3D card too */
static GLuint tex[2];                             /* (then) the picture shown, and the next one ... */
static int tw[2], th[2];                          /* ... and their sizes */
static unsigned shown;
uint32_t sieos_gl_texture(GLuint id);             /* (Mesa's, mesa.patch) */
static EGLDisplay dpy;
static EGLConfig cfg;
static EGLContext ctx;
static EGLSurface srf = EGL_NO_SURFACE;

static long call(uint64_t op, uint64_t a, uint64_t b, const void *s, size_t sn, void *r, size_t rn)
{
    sieos_msg_t m = { .w = { op, (uint64_t)win, a, b }, .sbuf = s, .slen = sn, .rbuf = r, .rlen = rn };
    return sieos_call("atlas", &m);
}

static void *reader(void *arg)
{
    (void)arg;
    atlas_event_t e[16];
    for (int end = 0; !end; ) {
        long n = call(ATLAS_WIN_EVENT, 0, 0, 0, 0, e, sizeof e);
        pthread_mutex_lock(&mu);
        if (n < 0 && n != -EINTR) closed = 1;
        for (long i = 0; i < n && i < 16; i++) {
            if (e[i].type == ATW_SIZE) { want_w = e[i].x; want_h = e[i].y; }
            if (e[i].type == ATW_CLOSE) closed = 1;
            if (ew - er < NEV) ev[ew++ % NEV] = e[i];
        }
        end = closed;
        pthread_cond_broadcast(&cv);
        pthread_mutex_unlock(&mu);
    }
    return 0;
}

/* Mesa's surface and atlas's buffer, of the window's size -> 0 */
static int resize(int w, int h)
{
    uint64_t id;
    size_t size = ((size_t)w * h * 4 + 4095) & ~(size_t)4095;
    EGLint at[] = { EGL_WIDTH, w, EGL_HEIGHT, h, EGL_NONE };
    EGLSurface s = eglCreatePbufferSurface(dpy, cfg, at);
    if (s == EGL_NO_SURFACE) return -1;
    if (!eglMakeCurrent(dpy, s, s, ctx)) { eglDestroySurface(dpy, s); return -1; }
    if (srf != EGL_NO_SURFACE) eglDestroySurface(dpy, srf);
    if (!asked++) oncard = !strncmp((const char *)glGetString(GL_RENDERER), "virgl", 5) && !call(ATLAS_WIN_CARD, 0, 0, 0, 0, 0, 0);
    srf = s;
    if (oncard) {
        if (!tex[0]) glGenTextures(2, tex);
        pw = w; ph = h;
        return 0;
    }
    if (getrandom(&id, sizeof id, 0) != sizeof id) return -1;
    id &= ~(1ULL << 63);
    if (sieos_shm_create(id, size) < 0) return -1;
    uint32_t *p = sieos_shm_map(id);
    long e = p ? call(ATLAS_WIN_BUFFER, id, (uint64_t)w | (uint64_t)h << 16, 0, 0, 0, 0) : -ENOMEM;
    sieos_shm_close(id);
    if (e < 0) { if (p) munmap(p, size); return -1; }
    if (px) munmap(px, psize);
    px = p; pw = w; ph = h; psize = size;
    free(row);
    return (row = malloc((size_t)w * h * 4)) ? 0 : -1;
}

static int fail(const char *what) { fprintf(stderr, "glwin: %s\n", what); glwin_close(); return -1; }

int glwin_card(void)
{
    static uint8_t caps[4096];
    sieos_msg_t m = { .w = { G3_CAPS }, .rbuf = caps, .rlen = sizeof caps };
    if (access("/bin/vgpu", X_OK) || sieos_call("gpu3d", &m) <= 0) return 0;
    setenv("GALLIUM_DRIVER", "virpipe", 0);       /* (Mesa's name for virgl through its test back end) */
    return 1;
}

int glwin_open(const char *title, int raw)
{
    static const EGLint ca[] = { EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT,
                                 EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_DEPTH_SIZE, 16, EGL_NONE };
    static const EGLint xa[] = { EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE };
    EGLint n = 0;
    glwin_card();
    dpy = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    if (!eglInitialize(dpy, 0, 0) || !eglChooseConfig(dpy, ca, &cfg, 1, &n) || !n ||
        (ctx = eglCreateContext(dpy, cfg, EGL_NO_CONTEXT, xa)) == EGL_NO_CONTEXT) return fail("no OpenGL");
    win = call(ATLAS_WIN_OPEN, 0, 0, title, strlen(title), 0, 0);
    if (win < 0) return fail("no window: start it from the desktop");
    if (raw) call(ATLAS_WIN_RAWKEYS, 1, 0, 0, 0, 0, 0);
    pthread_t t;
    if (pthread_create(&t, 0, reader, 0)) return fail("no thread");
    pthread_detach(t);
    pthread_mutex_lock(&mu);
    while (!want_w && !closed) pthread_cond_wait(&cv, &mu);
    int w = want_w, h = want_h, end = closed;
    pthread_mutex_unlock(&mu);
    return end || resize(w, h) ? fail("no picture") : 0;
}

int glwin_event(atlas_event_t *e)
{
    pthread_mutex_lock(&mu);
    int has = er != ew;
    if (has) *e = ev[er++ % NEV];
    pthread_mutex_unlock(&mu);
    return has;
}

void glwin_size(int *w, int *h) { *w = pw; *h = ph; }

static int card(void)                             /* the picture to the card's screen -> 0 */
{
    GLint was;
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &was);
    glBindTexture(GL_TEXTURE_2D, tex[shown ^= 1]);
    if (tw[shown] != pw || th[shown] != ph) {     /* (only this one: the window shows the other until this is drawn) */
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, tw[shown] = pw, th[shown] = ph, 0, GL_RGBA, GL_UNSIGNED_BYTE, 0);
    }
    glCopyTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 0, 0, pw, ph);
    glBindTexture(GL_TEXTURE_2D, (GLuint)was);
    glFlush();
    uint32_t r = sieos_gl_texture(tex[shown]);
    return !r || call(ATLAS_WIN_CARD, r, (uint64_t)pw | (uint64_t)ph << 16, 0, 0, 0, 0) < 0;
}

static void readback(void)
{
    glPixelStorei(GL_PACK_ALIGNMENT, 4);
    glReadPixels(0, 0, pw, ph, GL_BGRA_EXT, GL_UNSIGNED_BYTE, row);
    for (int y = 0; y < ph; y++) {                /* (OpenGL's first row is the lowest) */
        uint32_t *d = px + (size_t)y * pw;
        const uint32_t *s = row + (size_t)(ph - 1 - y) * pw;
        for (int x = 0; x < pw; x++) d[x] = s[x] & 0xffffff;
    }
    atlas_rect_t all = { 0, 0, pw, ph };
    call(ATLAS_WIN_DAMAGE, 0, 0, &all, sizeof all, 0, 0);
}

int glwin_swap(void)
{
    if (!oncard) readback();
    else if (card()) {                            /* (the desktop left the card) */
        oncard = 0;
        if (!resize(pw, ph)) readback();
    }
    pthread_mutex_lock(&mu);
    int w = want_w, h = want_h, end = closed;
    pthread_mutex_unlock(&mu);
    return end || ((w != pw || h != ph) && resize(w, h)) ? -1 : 0;
}

void glwin_title(const char *title) { call(ATLAS_WIN_TITLE, 0, 0, title, strlen(title), 0, 0); }

void glwin_close(void)
{
    if (win >= 0) call(ATLAS_WIN_CLOSE, 0, 0, 0, 0, 0, 0);
    win = -1;
    if (dpy) eglTerminate(dpy);
    dpy = 0;
}
