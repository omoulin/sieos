/*
 * glwin.h - OpenGL ES in a window of the desktop (docs/gl.md): a Mesa EGL
 * context whose pictures are shown in an atlas window (mk/atlas.h). One
 * window a program; every call from the thread that opened it.
 *
 * Part of SIEOS. (c) Olivier Moulin. SPDX-License-Identifier: GPL-3.0-only
 */
#pragma once
#include <mk/atlas.h>

int  glwin_open(const char *title, int raw);  /* raw: keys pressed and released (ATW_RAWKEY) -> 0, the context
                                                 current; -1: no desktop or no OpenGL (said on stderr) */
int  glwin_event(atlas_event_t *e);           /* the next event, without waiting -> 1; 0: none */
void glwin_size(int *w, int *h);              /* what to draw, for glViewport; changes only in glwin_swap */
int  glwin_swap(void);                        /* show the picture -> 0; -1: the window is closed */
void glwin_title(const char *title);
void glwin_close(void);
int  glwin_card(void);                        /* a program with no window: before its first EGL call, so the 3D
                                                 card draws if there is one -> 1; 0: the processor will */
