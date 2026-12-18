/*
 * gldemo.c - OpenGL on SIEOS (docs/gl.md): a lit, chequered cube turns in a
 * window, drawn by shaders. Drag it to turn it, the wheel brings it nearer,
 * Esc ends. It says which renderer draws, and at the end how fast.
 *
 * Part of SIEOS. (c) Olivier Moulin. SPDX-License-Identifier: GPL-3.0-only
 */
#include <math.h>
#include <stdio.h>
#include <time.h>
#include <GLES2/gl2.h>
#include "glwin.h"

static const char vs[] =
    "attribute vec3 p, n; attribute vec2 t; uniform mat4 m; uniform mat3 r; varying vec3 vn; varying vec2 vt;\n"
    "void main() { gl_Position = m * vec4(p, 1.0); vn = r * n; vt = t; }\n";
static const char fs[] =
    "precision mediump float; varying vec3 vn; varying vec2 vt;\n"
    "void main() {\n"
    "    vec2 q = floor(vt * 4.0);\n"
    "    vec3 c = mod(q.x + q.y, 2.0) < 0.5 ? vec3(1.0, 0.78, 0.2) : vec3(0.16, 0.3, 0.75);\n"
    "    float l = max(dot(normalize(vn), normalize(vec3(0.4, 0.6, 1.0))), 0.0);\n"
    "    gl_FragColor = vec4(c * (0.25 + 0.75 * l), 1.0);\n"
    "}\n";

static GLuint shader(GLenum type, const char *src)
{
    GLuint s = glCreateShader(type);
    GLint ok;
    char log[512] = "";
    glShaderSource(s, 1, &src, 0);
    glCompileShader(s);
    glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (!ok) { glGetShaderInfoLog(s, sizeof log, 0, log); fprintf(stderr, "gldemo: shader: %s\n", log); }
    return ok ? s : 0;
}

static int cube(float *v)                         /* 36 corners: place, normal, texture -> how many */
{
    static const int corner[6][2] = { { 0, 0 }, { 1, 0 }, { 1, 1 }, { 0, 0 }, { 1, 1 }, { 0, 1 } };
    int k = 0;
    for (int f = 0; f < 6; f++)
        for (int i = 0; i < 6; i++, k++, v += 8) {
            int a = f / 2, side = f & 1, u = corner[i][side], w = corner[i][!side];   /* (seen from outside: anticlockwise) */
            float s = side ? -1 : 1;
            for (int j = 0; j < 6; j++) v[j] = 0;
            v[a] = s; v[(a + 1) % 3] = (float)(2 * u - 1); v[(a + 2) % 3] = (float)(2 * w - 1);
            v[3 + a] = s;
            v[6] = (float)u; v[7] = (float)w;
        }
    return k;
}

static double now(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec + (double)t.tv_nsec / 1e9;
}

int main(void)
{
    if (glwin_open("OpenGL", 0)) return 1;
    printf("gldemo: %s, %s\n", glGetString(GL_RENDERER), glGetString(GL_VERSION));
    fflush(stdout);
    GLuint v = shader(GL_VERTEX_SHADER, vs), f = shader(GL_FRAGMENT_SHADER, fs), pr = glCreateProgram();
    GLint ok = 0;
    glAttachShader(pr, v); glAttachShader(pr, f);
    static const char *const at[] = { "p", "n", "t" };
    for (GLuint i = 0; i < 3; i++) glBindAttribLocation(pr, i, at[i]);
    glLinkProgram(pr);
    glGetProgramiv(pr, GL_LINK_STATUS, &ok);
    if (!v || !f || !ok) { fprintf(stderr, "gldemo: no shaders\n"); glwin_close(); return 1; }
    glUseProgram(pr);
    static float vert[36 * 8];
    int count = cube(vert);
    GLuint vb;
    glGenBuffers(1, &vb);
    glBindBuffer(GL_ARRAY_BUFFER, vb);
    glBufferData(GL_ARRAY_BUFFER, sizeof vert, vert, GL_STATIC_DRAW);
    static const int size[] = { 3, 3, 2 }, from[] = { 0, 3, 6 };
    for (GLuint i = 0; i < 3; i++) {
        glVertexAttribPointer(i, size[i], GL_FLOAT, GL_FALSE, 8 * sizeof(float), (void *)(from[i] * sizeof(float)));
        glEnableVertexAttribArray(i);
    }
    GLint um = glGetUniformLocation(pr, "m"), ur = glGetUniformLocation(pr, "r");
    glEnable(GL_DEPTH_TEST);
    glEnable(GL_CULL_FACE);

    float ax = 0.5f, ay = 0.6f, dist = 5;
    int held = 0, mx = 0, my = 0, frames = 0, end = 0;
    double t0 = now(), last = t0;
    while (!end) {
        atlas_event_t e;
        while (glwin_event(&e)) {
            if (e.type == ATW_KEY && e.code == 27) end = 1;
            if (e.type != ATW_POINTER) continue;
            if (held && e.buttons) { ay += (float)(e.x - mx) * 0.01f; ax += (float)(e.y - my) * 0.01f; }
            held = e.buttons; mx = e.x; my = e.y;
            dist = fminf(fmaxf(dist + (float)e.wheel * 0.3f, 3), 12);
        }
        double t = now();
        if (!held) ay += (float)(t - last) * 0.8f;
        last = t;
        int w, h;
        glwin_size(&w, &h);
        float cx = cosf(ax), sx = sinf(ax), cy = cosf(ay), sy = sinf(ay);
        float r[9] = { cy, sx * sy, -cx * sy,  0, cx, sx,  sy, -sx * cy, cx * cy };   /* (columns) */
        float z = 2.2f, n = 1, fa = 20, a = (float)h / (float)w, m[16];
        for (int c = 0; c < 4; c++) {
            float x = c < 3 ? r[c * 3] : 0, y = c < 3 ? r[c * 3 + 1] : 0, d = c < 3 ? r[c * 3 + 2] : -dist;
            m[c * 4] = x * z * a; m[c * 4 + 1] = y * z;
            m[c * 4 + 2] = d * (fa + n) / (n - fa) + (c == 3 ? 2 * fa * n / (n - fa) : 0);
            m[c * 4 + 3] = -d;
        }
        glViewport(0, 0, w, h);
        glClearColor(0.06f, 0.08f, 0.16f, 1);
        glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
        glUniformMatrix4fv(um, 1, GL_FALSE, m);
        glUniformMatrix3fv(ur, 1, GL_FALSE, r);
        glDrawArrays(GL_TRIANGLES, 0, count);
        if (glwin_swap()) end = 1;
        frames++;
    }
    int w, h;
    glwin_size(&w, &h);
    printf("gldemo: %d pictures of %d x %d, %.1f a second, GL error %x\n", frames, w, h, frames / (now() - t0), glGetError());
    glwin_close();
    return 0;
}
