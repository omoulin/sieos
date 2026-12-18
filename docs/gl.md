# OpenGL

Part of SIEOS. (c) Olivier Moulin. SPDX-License-Identifier: GPL-3.0-only

[Mesa](https://mesa3d.org) 26.2.5 on SIEOS: OpenGL ES 2 and 3.1, with
shaders, in a window of the desktop. The **processor** draws (Mesa's
softpipe): 21 pictures a second of the demo at 925 x 661 in QEMU on the PC; no
graphics card is used yet (below). It is an
add-on ([packages.md](packages.md)): `make pkg-gl`, then
`pkg install gl.pkg` (or `pkg install gl`, from the repository).

![A cube drawn by shaders](screens/gl.png)

**OpenGL demo** in the menu, or `gldemo` in a terminal: a chequered, lit
cube. Drag it to turn it, the wheel brings it nearer, Esc ends. In a
terminal it says which renderer draws, and at the end how many pictures a
second.

## A program of one's own

A SIEOS program is one static file, so Mesa is linked into it (about
18 MB; the package is compressed to 4). `make gl` builds the libraries in
`build/gl`, for a program made on the PC with the C library and clang that
the browser uses ([webkit-plan.md](webkit-plan.md)). `user/gl/glwin.h` is
the window:

```c
#include <GLES2/gl2.h>
#include "glwin.h"

if (glwin_open("Title", 0)) return 1;     /* the context is current */
do {
    int w, h;
    atlas_event_t e;
    while (glwin_event(&e)) { ... }       /* keys, the pointer (mk/atlas.h) */
    glwin_size(&w, &h);
    glViewport(0, 0, w, h);
    ...                                   /* draw */
} while (!glwin_swap());                  /* -1: the window is closed */
glwin_close();
```

`user/gl/gl.mk` shows how `gldemo` is compiled and linked (`GL_CFLAGS`,
`GL_LIBS`, with the C++ compiler). Without a window, EGL's own calls work
as on Linux (`eglGetDisplay(EGL_DEFAULT_DISPLAY)`, a pbuffer surface).
Desktop OpenGL is built in too (`eglBindAPI(EGL_OPENGL_API)`, its functions
from `eglGetProcAddress`), but nothing here tests it.

## How it is built

| File | What it is |
|---|---|
| `user/gl/gl.mk` | fetches Mesa and the tools its build needs (flex, Python's mako and yaml), all pinned by SHA-256; builds it |
| `user/gl/mesa.patch` | Mesa's build: no kernel display driver (its "pseudo-drm" way), static libraries |
| `user/gl/compat/` | two small headers its `drm.h` wants |
| `user/gl/glwin.c` | the window: Mesa draws off-screen, the picture is read back into the memory atlas shows |
| `user/gl/gldemo.c` | the demo |

`make gl-test` (`tools/gltest.py`) installs the package on a test disk and
looks at the demo in QEMU: the cube in its colours, turning, the window
made bigger, the renderer's name, no OpenGL error.

## Not yet: a graphics card

1. **In QEMU**: its `virtio-gpu` card with 3D passes OpenGL on to the PC's
   card. It needs a SIEOS driver for that card (contexts, buffers,
   command streams) and Mesa's `virgl` driver with a SIEOS part in place
   of Linux's `/dev/dri`.
2. **Real cards** (the laptop's Intel and NVIDIA, the Pis' V3D): Mesa has
   the half that makes commands; the half in the kernel on Linux (memory,
   queues, resets, firmware) must be written for each. The same work as
   for sia's model: [gpu-plan.md](gpu-plan.md).
