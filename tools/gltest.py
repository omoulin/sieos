#!/usr/bin/env python3
"""OpenGL tested in QEMU (make gl-test, docs/gl.md): gldemo, from its
package, on the desktop: its cube is drawn in its colours, lit, and turns;
the window made bigger is drawn at its new size; Esc ends it; which
renderer drew (QEMU's 3D card when there is one), how fast, and no OpenGL
error, from what it printed; then it starts a second time.

    gltest.py CPUS SHOTS IMAGE QEMU...

Part of SIEOS. (c) Olivier Moulin. SPDX-License-Identifier: GPL-3.0-only
"""
import os, re, sys, time
from qdesk import Desk

cpus, shots, image, cmdline = int(sys.argv[1]), sys.argv[2], sys.argv[3], sys.argv[4:]
os.makedirs(shots, exist_ok=True)
d = Desk(shots, image, cmdline, tag="gl")
d.login(cpus)

def check(name, cond, detail):
    if not cond:
        d.fail(f"{name}: {detail}")
    print(f"ok: {name} ({detail})")

def picture(shot, box):
    """The window's insides, a pixel in 5 each way -> [(r, g, b)]"""
    w, _, p = shot
    x0, y0, x1, y1 = box
    return [tuple(p[(y * w + x) * 3:(y * w + x) * 3 + 3]) for y in range(y0 + 30, y1 - 30, 5) for x in range(x0 + 30, x1 - 30, 5)]

def share(pix, f):
    return sum(map(f, pix)) / len(pix)

yellow, blue = (lambda c: c[0] > c[2] + 40), (lambda c: c[2] > c[0] + 25 and c[2] > 60)
d.send("gldemo")                                   # (from the serial console: what it prints is read here)
d.wait("atlas: window 17 opened by pid", 30)
d.wait("atlas: dbg window 17 at ", 30)
end, a = time.time() + 60, []
while not a or (share(a, yellow) < 0.02 and time.time() < end):
    time.sleep(1)
    box = d.window(17)
    d.mouse_to(1900, 1060)
    a = picture(d.shot("gl-1-cube"), box)
check("the cube is drawn", share(a, yellow) > 0.02 and share(a, blue) > 0.02 and len(set(a)) > 4,
      f"{share(a, yellow):.0%} yellow, {share(a, blue):.0%} blue, {len(set(a))} shades")
time.sleep(0.7)
b = picture(d.shot("gl-2-turned"), box)
moved = sum(x != y for x, y in zip(a, b)) / len(a)
check("it turns", moved > 0.03, f"{moved:.0%} of the picture changed")
d.click_pic(*d.latest("wzoom", 17))
time.sleep(2)
big = d.window(17)
d.mouse_to(1900, 1060)
c = picture(d.shot("gl-3-big"), big)
area = lambda q: (q[2] - q[0]) * (q[3] - q[1])
check("the window made bigger", area(big) > area(box) * 1.2 and share(c, yellow) > 0.02, f"{area(big) / area(box):.1f} times as big, the cube in it")
d.keys("esc")
d.wait("a second, GL error", 10)
d.pump(0.5)
t = d.full.decode(errors="replace")
check("the renderer", "Mesa" in t, re.findall(r"gldemo: (.*Mesa.*?)\r?\n", t)[-1])
check("no OpenGL error", "GL error 0" in t, re.findall(r"gldemo: (\d+ pictures.*?)\r?\n", t)[-1])
if any("virtio-gpu-gl" in a or "virtio-vga-gl" in a for a in cmdline):       # (QEMU's 3D card: it must be the one that drew)
    check("the 3D card drew", "gldemo: virgl" in t, "through /bin/vgpu")
n = len(d.full)
d.send("gltex")                                    # (tests/gl/gltex.c: 16 MiB there and back)
end = time.time() + 60
while not re.search(rb"gltex: .*: (ok|FAIL)\r?\n", d.full[n:]) and time.time() < end:
    d.pump(0.5)
x = re.findall(r"gltex: (.*?)\r?\n", d.full[n:].decode(errors="replace"))
check("a large texture and buffer, there and back", x and x[-1].endswith(": ok"), "; ".join(x))
n = len(d.full)
d.send("gldemo")                                   # (again: the first one's context and textures are gone)
end = time.time() + 30
while not re.search(rb"gldemo: .*Mesa [0-9.]+\r?\n", d.full[n:]) and time.time() < end:
    d.pump(0.5)
check("a second start", re.search(rb"gldemo: .*Mesa [0-9.]+\r?\n", d.full[n:]), "it draws again")
d.qemu.kill()
print("PASS")
