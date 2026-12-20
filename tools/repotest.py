#!/usr/bin/env python3
"""The package repository (docs/packages.md): SIEOS booted without a window,
/bin/pkg against a copy of repo/ARCH on the host's web server (its address
in /etc/pkg.conf). As root: pkg search; an unknown name; a package not the
one the index names refused, nothing left; pkg install NAME, the program
runs; installed again: already the newest; a newer version published:
search says so; an upgrade that is damaged, then one cut short: the old
version still runs; pkg upgrade; nothing more to upgrade; a damaged index;
pkg remove; a package that replaces another, and back; the songs (a large package) installed and removed. As alice: search works, install is refused.
Usage: repotest.py <cpus> <disk image> <repo/ARCH> <qemu command line...> (make repo-test)

Part of SIEOS. (c) Olivier Moulin. SPDX-License-Identifier: GPL-3.0-only
"""
import atexit, glob, http.server, os, select, shutil, subprocess, sys, tempfile, threading, time
import pkg as hostpkg                               # (tools/pkg.py)
import qserial                                      # (tools/qserial.py: typing on the console)
SLOW = float(os.environ.get("SIEOS_SLOW", "1"))     # emulated processors: everything takes longer

cpus, image, src, cmdline = int(sys.argv[1]), sys.argv[2], sys.argv[3].rstrip("/"), sys.argv[4:]
arch = os.path.basename(src)
copy = image + ".repo"
shutil.copyfile(image, copy)
cmdline = [a.replace(image, copy) if a.startswith("file=") else a for a in cmdline]
tmp = tempfile.mkdtemp()
atexit.register(shutil.rmtree, tmp, True)
www = os.path.join(tmp, "repo", arch)
shutil.copytree(src, www, ignore=shutil.ignore_patterns("model-large-*"))
for f in glob.glob(os.path.join(os.path.abspath(src), "model-large-*")):      # (1 GB, only read: not copied)
    os.symlink(f, os.path.join(www, os.path.basename(f)))
index = os.path.join(www, "packages.txt")

class Quiet(http.server.SimpleHTTPRequestHandler):
    def __init__(self, *a, **k): super().__init__(*a, directory=tmp, **k)
    def log_message(self, *a): pass
srv = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Quiet)
threading.Thread(target=srv.serve_forever, daemon=True).start()

def package():                                      # python's package file, as published now
    return glob.glob(os.path.join(www, "python-*.pkg"))[0]

def damage(path, cut=False):
    """Change a byte of its data (or cut it) -> the good bytes."""
    good = open(path, "rb").read()
    b = bytearray(good)
    b[len(b) // 2] ^= 0x55
    open(path, "wb").write(good[:len(good) // 2] if cut else b)
    return good

qemu = subprocess.Popen(cmdline, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
atexit.register(lambda: qemu.poll() is None and qemu.kill())
out = b""
fails = 0

def expect(text, timeout=30):
    """Wait for text; return what came before it."""
    global out
    end = time.time() + timeout * SLOW
    while text.encode() not in out:
        left = end - time.time()
        if left <= 0 or qemu.poll() is not None:
            sys.exit(f"FAIL: waiting for {text!r}\n--- output ---\n{out.decode(errors='replace')[-3000:]}")
        if select.select([qemu.stdout], [], [], left)[0]:
            out += qemu.stdout.read1(65536)
    i = out.index(text.encode())
    before, out = out[:i], out[i + len(text):]
    return before.decode(errors="replace")

def send(line):
    qserial.type_line(qemu, line)

def run(cmd, prompt="# ", timeout=120):
    send(cmd)
    return expect(prompt, timeout)

def ok(name, cond, r=""):
    global fails
    print(f"{'ok' if cond else 'FAIL'}: {name} ({' | '.join(l.strip() for l in r.strip().splitlines()[1:])[-400:]})")
    fails += not cond

def login(user, password, prompt):
    expect("login: "); send(user)
    expect("Password: "); send(password)
    expect(f"{user}@sieos:"); expect(prompt)

expect(f"mk: {cpus} CPU")
expect("first start")
for p in ("New password", "Again: "): expect(p); send("rootpass1")
expect("user name"); send("alice")
expect("full name"); send("Alice")
for p in ("New password", "Again: "): expect(p); send("alicepass1")
login("root", "rootpass1", "# ")
run(f"echo repo http://10.0.2.2:{srv.server_address[1]}/repo > /etc/pkg.conf")

with open(package(), "rb") as f: v1 = hostpkg.field(hostpkg.read_manifest(f), "version")
r = run("pkg search")
ok("pkg search", "python " in r and "scriptures " in r and v1 in r and "installed]" not in r, r)
r = run("pkg search MICROPYTHON")
ok("pkg search WORD", "python " in r and "scriptures " not in r, r)
r = run("pkg install nothing")
ok("an unknown name", "not in the repository" in r, r)
good = damage(package())
r = run("pkg install python")
ok("a damaged package: refused, nothing left", "not installed" in r and "no such" in run("ls /bin/python") and "no packages" in run("pkg list"), r)
# whole and right in itself (its own SHA-256s agree), but not the one the index names
with open(package(), "wb") as f: f.write(good.replace(b"\nsummary ", b"\nsummary X", 1))
r = run("pkg install python")
ok("another package than the index's: refused, nothing left", "not the package" in r and "no such" in run("ls /bin/python") and "no packages" in run("pkg list"), r)
open(package(), "wb").write(good)
r = run("pkg install python")
ok("pkg install NAME", f"python {v1} installed:" in r and "42" in run("python -c print(6*7)"), r)
r = run("pkg install python")
ok("again: already the newest", "already installed" in r, r)
r = run("pkg upgrade")
ok("pkg upgrade: nothing to do", "nothing to upgrade" in r, r)

# a newer version: an example more, published as make repo does
p = os.path.join(tmp, "new.pkg")
open(os.path.join(tmp, "new.py"), "w").write("print('from the new version')\n")
hostpkg.build(p, "python", v1, ["/src/python"], [(os.path.join(tmp, "new.py"), "/src/python/new.py", "644")], [], "Python, newer")
sys.stdout.flush()
subprocess.run([sys.executable, hostpkg.__file__, "repo", www, p], check=True)
with open(package(), "rb") as f: v2 = hostpkg.field(hostpkg.read_manifest(f), "version")
r = run("pkg search python")
ok("search: an older one is installed", v2 in r and v2 != v1 and "older one installed" in r, r)
for cut in (False, True):
    good = damage(package(), cut)
    r = run("pkg upgrade")
    ok(f"a {'cut short' if cut else 'damaged'} upgrade: the old version kept", "is kept" in r and v1 in run("pkg list")
       and "42" in run("python -c print(6*7)") and "no such" in run("ls /etc/pkg.new"), r)
    open(package(), "wb").write(good)
r = run("pkg upgrade")
ok("pkg upgrade", f"{v1} -> {v2}" in r and f"python {v2} installed:" in r and "from the new version" in run("cat /src/python/new.py")
   and "no such" in run("ls /bin/python") and "no such" in run("ls /etc/pkg.new"), r)
r = run("pkg upgrade python")
ok("pkg upgrade NAME: nothing more", "nothing to upgrade" in r, r)
good = open(index, "rb").read()
open(index, "wb").write(good[:-6])
r = run("pkg search")
ok("an index cut short: refused", "cut short" in r, r)
open(index, "wb").write(good)
r = run("pkg remove python")
ok("pkg remove", "python removed" in r and "no packages" in run("pkg list"), r)
# a package that replaces another, as model-large does model: only once it is whole; and back
for n, rep in (("small", []), ("big", ["small"])):
    t = os.path.join(tmp, n)
    open(t, "wb").write(os.urandom(200000))          # (cut in half: in the data, not the manifest)
    hostpkg.build(t + ".pkg", n, "1", ["/models"], [(t, f"/models/{n}.gguf", "644")], [], n, rep)
subprocess.run([sys.executable, hostpkg.__file__, "repo", www, os.path.join(tmp, "small.pkg"), os.path.join(tmp, "big.pkg")],
               check=True, stdout=subprocess.DEVNULL)
run("pkg install small")
big = os.path.join(www, "big-1.pkg")
good = damage(big, True)
r = run("pkg install big")
ok("a replacement cut short: the one it replaces stays", "not installed" in r and "small " in run("pkg list") and "big.gguf" not in (l := run("ls /models")) and "small.gguf" in l, r)
open(big, "wb").write(good)
r = run("pkg install big")
ok("pkg install big: it replaces small", "small removed: big replaces it" in r and "small " not in run("pkg list")
   and "small.gguf" not in (l := run("ls /models")) and "big.gguf" in l, r)
r = run("pkg install small")
ok("pkg install small: back to it", "big removed: small replaces it" in r and "big " not in run("pkg list")
   and "big.gguf" not in (l := run("ls /models")) and "small.gguf" in l, r)
run("pkg remove small")
r = run("pkg install songs")
ok("the songs: installed", "installed:" in r and "adagio-oboe.mp3" in run("ls /lib/music/songs"), r)
r = run("pkg remove songs")
ok("the songs: removed", "songs removed" in r and "no such" in run("ls /lib/music/songs"), r)
send("exit")
login("alice", "alicepass1", "$ ")
r = run("pkg search", "$ ")
ok("alice: pkg search", "scriptures " in r, r)
r = run("pkg install scriptures", "$ ")
ok("alice: pkg install refused", "only root" in r, r)
qemu.kill()
print("PASS" if not fails else f"FAIL: {fails} check(s)")
sys.exit(1 if fails else 0)
