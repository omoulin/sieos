# OpenGL

Part of SIEOS. (c) Olivier Moulin. SPDX-License-Identifier: GPL-3.0-only

[Mesa](https://mesa3d.org) 26.2.5 on SIEOS: OpenGL ES 2 and 3.1, with
shaders, in a window of the desktop. In QEMU with its **3D card**, the
PC's own graphics card draws (Mesa's virgl); elsewhere the **processor**
does (Mesa's softpipe). It is an add-on ([packages.md](packages.md)):
`make pkg-gl`, then `pkg install gl.pkg` (or `pkg install gl`, from the
repository).

| `gldemo` at 1656 x 957, in QEMU on the PC | Pictures a second |
|---|---|
| x86-64, the processor | 24 |
| x86-64, the 3D card (the PC's Intel graphics) | 167 |
| arm64 (emulated), the processor | 1.2 |
| arm64 (emulated), the 3D card | 110 |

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
| `user/gl/mesa.patch` | Mesa's build: no kernel display driver (its "pseudo-drm" way), static libraries; virgl without its Linux half |
| `user/gl/virgl_sieos.c` | virgl's requests as messages to `vgpu` |
| `user/vgpu/vgpu.c` | the driver of QEMU's 3D card |
| `user/gl/compat/` | three small headers of Linux's it includes |
| `user/gl/glwin.c` | the window: Mesa draws off-screen, the picture is read back into the memory atlas shows |
| `user/gl/gldemo.c` | the demo |

`make gl-test` (`tools/gltest.py`) installs the package on a test disk and
looks at the demo in QEMU: the cube in its colours, turning, the window
made bigger, the renderer's name, no OpenGL error.

`make GPU3D=1 gl-test` does the same on QEMU's 3D card.

## The 3D card in QEMU

```sh
make PKGS=gl pkg-disk        # once, SIEOS not running: the package onto your disk
make GPU3D=1 run
```

`GPU3D=1` gives QEMU a card with 3D, `virtio-vga-gl` (arm64:
`virtio-gpu-gl-pci`; QEMU built with OpenGL and virglrenderer; a window
with `gl=on`). With the package installed the **desktop is on it too**;
without, on x86-64, the same card is a plain VGA.

    program: Mesa's virgl driver          makes the card's commands
       | port "gpu3d" (mk/gpu3d.h)        messages: commands, pixels
    vgpu (user/vgpu, a driver)            a context a program, its own textures
       | virtio queue
    QEMU, virglrenderer                   the PC's OpenGL and its card

Mesa's part is its test back end (`winsys/virgl/vtest`) with one file
replaced, `user/gl/virgl_sieos.c`: what it sends through a socket on Linux
is a message here. `glwin_open` asks the server; with no 3D card, or
if the program set `GALLIUM_DRIVER` to `softpipe`, the processor draws. A program without
a window calls `glwin_card()` before its first EGL call to have the same choice.

**The screen.** atlas asks `vgpu` for it (`G3_SCREEN`) and sends what it
draws as boxes of one picture (`G3_SHOW`, `user/atlas/card.c`). A program's
picture stays on the card: `glwin_swap` copies it to one of two textures
and gives atlas its number (`ATLAS_WIN_CARD`); atlas leaves a hole in its
picture there, and `vgpu` has the card draw the windows, then the picture
over them, so a menu or a shadow over an OpenGL window is as over any
other. The card draws out of sight and copies what changed to the screen
once it is whole: the PC's window may look at any moment. (Glass over one shows it blurred as it was when the glass was last
drawn.) Only atlas, as root, may do this, and only with textures of the
program whose window it is. A program may lend
a texture to another, whose window it is in (`G3_LEND`), and a texture may
fill only a part of a window, under what the program draws there
(`ATLAS_SEE`): the browser uses both. If the card stops answering, atlas goes to
another screen, and programs read their pictures back as on a machine
without it.

What it gives (x86-64, 1920 x 1080): an OpenGL window is shown 3 times as
often, for the 12 ms its picture took to come back are gone; each change of
the screen appears whole. The desktop's own drawing is the processor's
still, and costs the same: a full screen takes 2 ms to draw and 2 to hand
over, against 4 in video memory.

**The browser** (the package `web`) has Mesa in it too. With the desktop on
the card, WebKit draws pages with OpenGL, and a page's picture goes from
the process that draws it to the screen without leaving the card; the
toolbar and menus are the toolkit's, over it. Elsewhere, or with
`export WEB_GL=0`, the processor draws as before. The window at its
largest (1656 x 957), x86-64, pictures a second:

| | Scrolling a long page | 24 turning boxes and a canvas |
|---|---|---|
| plain VGA, the processor draws | 17 | (too slow to finish) |
| the 3D card's desktop, the processor draws | 23 | 27 |
| the 3D card draws, pictures read back | 23 | 30 |
| the 3D card draws, pictures stay there | 62 | 62 |

62 is the browser's own clock (16 ms), not the card's limit. If the card's
driver ends while a page is open, the desktop comes back but that page
does not: quit the browser and start it again.

QEMU cannot take a screenshot of such a card (`screendump`): the tests ask
its VNC server, on a socket in their folder (`tools/qdesk.py`).

A message holds 8 MiB of pixels; larger transfers go in pieces (but not
compressed textures: one over 8 MiB is refused).

## Not yet: real cards

The laptop's Intel and NVIDIA, the Pis' V3D: Mesa has the half that makes
commands; the half in the kernel on Linux (memory, queues, resets,
firmware) must be written for each. The same work as for sia's model:
[gpu-plan.md](gpu-plan.md).
