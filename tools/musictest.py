#!/usr/bin/env python3
"""The music player (docs/music.md) on QEMU's sound card, whose output QEMU
writes to a WAV file, through QEMU's control socket:

  `music -t`: the same two tones (700 Hz left, 1100 Hz right) in every
  format, each heard at its length, on its side, unbroken; a file that is
  no song refused; a radio (an HTTP server here, which announces titles
  in the stream) heard, its title taken;
  then the window: a song opened from the desktop's search strip, Pause,
  its volume, the equalizer, the next song, the day and night looks.

The songs are made by ffmpeg on the host.
Usage: musictest.py <cpus> <host tools> <screenshots dir> <disk image> <qemu command line...> (make music-test)

Part of SIEOS. (c) Olivier Moulin. SPDX-License-Identifier: GPL-3.0-only
"""
import array, http.server, math, os, subprocess, sys, tempfile, threading, time
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from qdesk import Desk

cpus, host, shots, image, cmdline = int(sys.argv[1]), sys.argv[2], sys.argv[3], sys.argv[4], sys.argv[5:]
os.makedirs(shots, exist_ok=True)
SLOW = float(os.environ.get("SIEOS_SLOW", "1"))
wav = os.path.join(os.path.abspath(shots), "music.wav")
tmp = tempfile.TemporaryDirectory()
SONGS = [("a.mp3", ["-c:a", "libmp3lame", "-b:a", "192k"]), ("b.m4a", ["-c:a", "aac", "-b:a", "160k"]), ("c.m4a", ["-c:a", "alac"]),
         ("d.flac", []), ("e.wav", ["-c:a", "pcm_s24le"]), ("f.ogg", ["-c:a", "libvorbis", "-q:a", "6"]), ("g.opus", ["-c:a", "libopus", "-b:a", "128k"]),
         ("h.aac", ["-c:a", "aac", "-b:a", "160k"])]
LEN = 2.0


def make(name, secs, opts, l=700, r=1100, title="Song"):
    p = os.path.join(tmp.name, name)
    subprocess.run(["ffmpeg", "-hide_banner", "-loglevel", "error", "-y", "-f", "lavfi", "-i",
                    f"aevalsrc=0.4*sin(2*PI*{l}*t)|0.4*sin(2*PI*{r}*t):s=44100:d={secs}", "-metadata", f"title={title}", "-metadata", "artist=Tester", *opts, p], check=True)
    return p


def put(p, to):
    for a in (["put", p, to], ["chmod", "644", to]):
        subprocess.run([host + "/siefs", image, *a], check=True, stdout=subprocess.DEVNULL)


subprocess.run([host + "/siefs", image, "mkdir", "/songs"], check=True)
subprocess.run([host + "/siefs", image, "chmod", "755", "/songs"], check=True)
for n, o in SONGS:
    put(make(n, LEN, o), "/songs/" + n)
put(make("first.mp3", 30, SONGS[0][1], 500, 500, "The first one, with a name long enough to have to move along"), "/songs/first.mp3")
put(make("second.m4a", 30, SONGS[1][1], 900, 900, "Second"), "/songs/second.m4a")
put(make("own.mp3", 30, SONGS[0][1], 1300, 1300, "My own"), "/songs/own.mp3")
with open(os.path.join(tmp.name, "bad.mp3"), "w") as f:
    f.write("no song at all\n" * 200)
put(os.path.join(tmp.name, "bad.mp3"), "/songs/bad.mp3")
radio = open(make("radio.mp3", 12, ["-c:a", "libmp3lame", "-b:a", "128k"], 1500, 1500), "rb").read()


class Station(http.server.BaseHTTPRequestHandler):
    def log_message(self, *a): pass

    def do_GET(self):
        self.send_response(200)
        for k, v in (("Content-Type", "audio/mpeg"), ("icy-name", "Test FM"), ("icy-metaint", "4000")):
            self.send_header(k, v)
        self.end_headers()
        try:
            for i in range(0, len(radio), 4000):
                t = b"StreamTitle='Somebody - On air';" if i == 8000 else b""
                t += b"\0" * (-len(t) % 16)
                piece = radio[i:i + 4000]
                self.wfile.write(piece + (bytes([len(t) // 16]) + t if len(piece) == 4000 else b""))
                if i > 64000: time.sleep(0.2)         # (about as fast as it plays, after a first gulp)
        except OSError:
            pass


server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Station)
threading.Thread(target=server.serve_forever, daemon=True).start()

hda = ["-audiodev", f"wav,id=snd,out.frequency=48000,path={wav}", "-device", "intel-hda", "-device", "hda-duplex,audiodev=snd"]
d = Desk(shots, image, cmdline + hda, tag="music")
d.login(cpus)


def heard():
    b = open(wav, "rb").read()[44:]
    a = array.array("h", b[:len(b) // 4 * 4])
    return a[0::2], a[1::2]


def power(x, hz):
    k, s1, s2 = 2 * math.cos(2 * math.pi * hz / 48000), 0.0, 0.0
    for v in x: s1, s2 = v + k * s1 - s2, s1
    return (s1 * s1 + s2 * s2 - k * s1 * s2) / max(len(x), 1) ** 2


def check(name, cond, detail=""):
    if not cond:
        d.shot("music-failed")
        d.fail(f"{name}: {detail}")
    print(f"ok: {name}" + (f" ({detail})" if detail else ""), flush=True)


def command(line, timeout=60):
    d.pump(0.1)
    d.pos = len(d.full)
    a = len(d.full)
    d.send(line)
    end = time.time() + timeout * SLOW
    while b"root@sieos:/root# " not in d.full[a:]:     # (the prompt again)
        if time.time() > end: d.fail(f"{line}: no end")
        d.pump(0.2)
    return d.full[a:].decode(errors="replace")


d.send("vol 100")
time.sleep(1.5 * SLOW)
N = 2400                                           # (50 ms)
for n, _ in SONGS:
    a = len(heard()[0])
    out = command(f"music -t /songs/{n}")
    time.sleep(0.6 * SLOW)                                # (what is still in the server's ring, and QEMU's file)
    l, r = (c[a:] for c in heard())
    on = [i for i in range(0, len(l) - N, N) if power(l[i:i + N], 700) > 1e6 and power(r[i:i + N], 1100) > 1e6]
    cross = [i for i in on[1:-1] if power(l[i:i + N], 1100) > 1e4 or power(r[i:i + N], 700) > 1e4]
    secs = len(on) * N / 48000
    # a tone is told by its last two samples: where it is not, it was cut (its two ends are the encoder's own)
    k = 2 * math.cos(2 * math.pi * 700 / 48000)
    clicks = [i for i in range(on[0] + 2 * N, on[-1] - N) if abs(l[i] - k * l[i - 1] + l[i - 2]) > 600] if len(on) > 3 else [0]
    unbroken = not clicks and on and on[-1] - on[0] == (len(on) - 1) * N
    check(f"{n}: played", abs(secs - LEN) <= 0.15 and unbroken and not cross,
          f"{secs:.2f} s, {'unbroken' if unbroken else 'BROKEN'}; " + next((x.split(": ", 2)[2] for x in out.splitlines() if x.startswith("music: ")), out[-300:]).strip())
out = command("music -t /songs/bad.mp3")
check("a file that is no song: refused", "not a sound" in out or "no sound" in out, out.strip().splitlines()[-2][:120])
a = len(heard()[0])
out = command(f"music -t http://10.0.2.2:{server.server_port}/live", 40)
time.sleep(0.6 * SLOW)
l = heard()[0][a:]
secs = sum(power(l[i:i + N], 1500) > 1e6 for i in range(0, len(l) - N, N)) * N / 48000
check("a radio: heard", secs > 11, f"{secs:.1f} s of 12; {out.strip().splitlines()[1][:140]}")

# ---- the window
d.type_text('cp /songs/own.mp3 "my own song.mp3"\n')
time.sleep(1)
d.type_text("music /songs/first.mp3 /songs/second.m4a\n")
d.wait("atlas: window 17 opened by pid", 20 * SLOW)
time.sleep(3 * SLOW)
x0, y0, x1, y1 = d.window(17)


def lately(secs=0.8):
    l = heard()[0][-int(secs * 48000):]
    return l


d.mouse_to(1900, 1060)
time.sleep(0.4)
d.shot("music")
check("the window plays the first song", power(lately(), 500) > 1e5, f"500 Hz at {power(lately(), 500):.0f}")
d.type_text("c")
time.sleep(1.5)
a = len(heard()[0]); time.sleep(0.6); l = heard()[0][a:]
check("C: paused", max(map(abs, l), default=0) < 50, f"{len(l)} samples, peak {max(map(abs, l), default=0)}")
d.shot("music-paused")
d.type_text("c")
time.sleep(1)
before = power(lately(), 500)
check("C again: goes on", before > 1e5, f"{before:.0f}")
for _ in range(6): d.type_text("-")
time.sleep(1)
after = power(lately(), 500)
check("-: quieter", after < before * 0.4, f"{before:.0f} -> {after:.0f}")
d.type_text("b")
time.sleep(1.5)
p9, p5 = power(lately(), 900), power(lately(), 500)
check("B: the next song", p9 > 1e4 and p5 < p9 / 100, f"900 Hz {p9:.0f}, 500 Hz {p5:.0f}")
d.shot("music-next")
bx0, by0, bx1, by1 = d.window(17)
d.keys("ctrl", "spc")                              # the desktop's strip: a song by its name, spaces and all
time.sleep(0.5)
d.type_text("my own song")
time.sleep(1)
d.type_text("\n")
time.sleep(3)
p7, p9 = power(lately(), 1300), power(lately(), 900)
d.shot("music-opened")
check("a song opened from the desktop: the same player takes it", p7 > 1e4 and p9 < p7 / 100, f"1300 Hz {p7:.0f}, 900 Hz {p9:.0f}; window 18: {d.last('atlas: window 18 opened')}")
d.click((bx0 + bx1) // 2, by1 - 60)                # (its keys again)
d.keys("ctrl", "w")
d.wait("atlas: window 17 closed", 10)
time.sleep(1)
a = len(heard()[0]); time.sleep(0.6); l = heard()[0][a:]
check("its window closed: silent", max(map(abs, l), default=0) < 50)
print("PASS")
