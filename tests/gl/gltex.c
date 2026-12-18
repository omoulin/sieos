/*
 * gltex.c - Pixels to the card and back (make gl-test, docs/gl.md): a
 * texture and a buffer larger than one message to the 3D card's server
 * (mk/gpu3d.h: 8 MiB), every byte compared; part of it changed and read again.
 *
 * Part of SIEOS. (c) Olivier Moulin. SPDX-License-Identifier: GPL-3.0-only
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <EGL/egl.h>
#include <GLES3/gl3.h>
#include "glwin.h"

#define N 2048
#define BUF (12u << 20)
static uint32_t pat(uint32_t i) { return i * 2654435761u ^ i >> 7; }

int main(void)
{
    static const EGLint ca[] = { EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT, EGL_NONE };
    static const EGLint sa[] = { EGL_WIDTH, 16, EGL_HEIGHT, 16, EGL_NONE }, xa[] = { EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE };
    glwin_card();
    EGLDisplay d = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    EGLConfig c;
    EGLint n = 0;
    if (!eglInitialize(d, 0, 0) || !eglChooseConfig(d, ca, &c, 1, &n) || !n) { printf("gltex: FAIL: no EGL\n"); return 1; }
    EGLSurface s = eglCreatePbufferSurface(d, c, sa);
    EGLContext x = eglCreateContext(d, c, EGL_NO_CONTEXT, xa);
    if (!eglMakeCurrent(d, s, s, x)) { printf("gltex: FAIL: no context\n"); return 1; }
    uint32_t *a = malloc(N * N * 4), *b = calloc(N * N, 4);
    if (!a || !b) return 1;
    for (uint32_t i = 0; i < N * N; i++) a[i] = pat(i);
    GLuint t, f, u;
    glGenTextures(1, &t);
    glBindTexture(GL_TEXTURE_2D, t);
    glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, N, N);
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, N, N, GL_RGBA, GL_UNSIGNED_BYTE, a);
    static uint32_t patch[100 * 50];
    for (uint32_t y = 0; y < 50; y++) for (uint32_t i = 0; i < 100; i++) a[(1000 + y) * N + 777 + i] = patch[y * 100 + i] = 0xff00ff00u + y * i;
    glTexSubImage2D(GL_TEXTURE_2D, 0, 777, 1000, 100, 50, GL_RGBA, GL_UNSIGNED_BYTE, patch);
    glGenFramebuffers(1, &f);
    glBindFramebuffer(GL_FRAMEBUFFER, f);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, t, 0);
    glReadPixels(0, 0, N, N, GL_RGBA, GL_UNSIGNED_BYTE, b);
    uint32_t bad = 0;
    for (uint32_t i = 0; i < N * N; i++) bad += a[i] != b[i];
    printf("gltex: a texture of %d x %d: %u pixels wrong, GL error %x\n", N, N, bad, glGetError());
    glGenBuffers(1, &u);
    glBindBuffer(GL_ARRAY_BUFFER, u);
    glBufferData(GL_ARRAY_BUFFER, BUF, a, GL_STATIC_DRAW);
    uint32_t wrong = 0;
    const uint32_t *m = glMapBufferRange(GL_ARRAY_BUFFER, 0, BUF, GL_MAP_READ_BIT);
    for (uint32_t i = 0; m && i < BUF / 4; i++) wrong += m[i] != a[i];
    printf("gltex: a buffer of %u MiB: %u words wrong, GL error %x\n", BUF >> 20, m ? wrong : BUF / 4, glGetError());
    printf("gltex: %s: %s\n", glGetString(GL_RENDERER), !bad && m && !wrong && !glGetError() ? "ok" : "FAIL");
    return bad || !m || wrong;
}
