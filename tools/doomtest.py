#!/usr/bin/env python3
"""Doom on the desktop (docs/doom.md), through QEMU's control socket: its
package is on the disk; alice starts it on a level from her terminal. The
window shows the level; the Up key held walks (the picture changes much),
released stops; Ctrl fires: heard in what the sound card plays; Ctrl+W, a
shortcut of the desktop, does not close the window while it plays; its
close box ends the program, which leaves its settings in ~/.doom.
Usage: doomtest.py <cpus> <screenshots dir> <disk image> <qemu command line...> (make doom-test)

Part of SIEOS. (c) Olivier Moulin. SPDX-License-Identifier: GPL-3.0-only
"""
import array, os, sys, time
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from qdesk import Desk

cpus, shots, image, cmdline = int(sys.argv[1]), sys.argv[2], sys.argv[3], sys.argv[4:]
wav = os.path.join(os.path.abspath(shots), "doom.wav")
os.makedirs(shots, exist_ok=True)
hda = ["-audiodev", f"wav,id=snd,out.frequency=48000,path={wav}", "-device", "intel-hda", "-device", "hda-duplex,audiodev=snd"]
d = Desk(shots, image, cmdline + hda, tag="doom")
d.login(cpus)

def key(name, down):
    d.q("input-send-event", events=[{"type": "key", "data": {"down": down, "key": {"type": "qcode", "data": name}}}])

def changed(a, b):
    """The share of the window's picture that clearly differs (a pixel in 7;
    not a shade: lights flicker)."""
    w, _, pa = a
    pb, n, t = b[2], 0, 0
    for y in range(y0, y1, 7):
        for x in range(x0, x1, 7):
            i = (y * w + x) * 3
            n += sum(abs(pa[i + k] - pb[i + k]) for k in range(3)) > 60; t += 1
    return n / t

def heard():
    """What was played so far (QEMU's WAV file, its header not yet final)."""
    b = open(wav, "rb").read()[44:]
    return array.array("h", b[:len(b) // 4 * 4])[0::2]

def check(name, cond, detail):
    if not cond:
        d.fail(f"{name}: {detail}")
    print(f"ok: {name} ({detail})")

d.type_text("doom -warp 1 1 -nomonsters\n")
d.wait("atlas: window 17 opened by pid", 15)
time.sleep(4)
bx0, by0, bx1, by1 = d.window(17)
mx, my = (bx0 + bx1) // 2, (by0 + by1) // 2
x0, x1, y0, y1 = mx - 250, mx + 250, my - 180, my + 120
d.mouse_to(1900, 1060)
time.sleep(0.3)
end, colours = time.time() + 60, 0
while colours <= 25 and time.time() < end:         # (an emulated processor takes its time to load it)
    time.sleep(1)
    a = d.shot("doom-1-start")
    w = a[0]
    colours = len({a[2][(y * w + x) * 3:(y * w + x) * 3 + 3] for y in range(y0, y1, 5) for x in range(x0, x1, 5)})
time.sleep(1)                                      # (the melting screen has gone)
a = d.shot("doom-1-start")
check("the level is on the screen", colours > 25, f"{colours} colours")
key("up", True); time.sleep(1.2)
b = d.shot("doom-2-walk")
check("Up held: it walks", changed(a, b) > 0.2, f"{changed(a, b):.0%} of the picture changed")
key("up", False); time.sleep(2)                    # (Doom slides a little before it stands)
a = d.shot("doom-3-stop"); time.sleep(1); b = d.shot("doom-4-still")
check("Up released: it stops", changed(a, b) < 0.1, f"{changed(a, b):.0%} changed in a second")
before = len(heard())
key("ctrl", True); time.sleep(0.4)
d.shot("doom-5-fire")
key("w", True); time.sleep(0.2); key("w", False); key("ctrl", False)
time.sleep(1.5)
new = heard()[before:]
peak = max(map(abs, new), default=0)
check("Ctrl fires: heard", peak > 2000, f"peak {peak} of 32767, {len(new) / 48000:.1f} s")
check("Ctrl+W does not close the game", d.last("atlas: window 17 closed") is None, "the window is there")
d.click_pic(*d.latest("wclose", 17))
d.wait("atlas: window 17 closed", 10)
time.sleep(1)
d.send("ls /home/alice/.doom")
d.wait("default.cfg", 10)
d.send("ps")
time.sleep(1.5)
d.pump(0.5)
ps = d.full.decode(errors="replace").rsplit("PID PPID", 1)      # (the last ps's table)
check("its close box ends it", len(ps) == 2 and " init" in ps[1] and "doom" not in ps[1], "settings in ~/.doom, no process left")
d.qemu.kill()
print("PASS")
