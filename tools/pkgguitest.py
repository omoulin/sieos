#!/usr/bin/env python3
"""The Packages window (user/packages, docs/packages.md) on the desktop, with
a copy of repo/ARCH on the host's web server, all as alice with the mouse
and the keyboard: opened from the menu; the repository's list; the filter;
a wrong password for root, then python installed (it runs, and is in the
menu at once); a newer version published: Refresh, Upgrade; a damaged
package: the dialog says why, nothing left; Remove; the window closed while
a large package installs: it is installed whole; no repository: it says so.
Usage: pkgguitest.py <cpus> <screenshots dir> <disk image> <repo/ARCH> <qemu command line...> (make pkg-gui-test)

Part of SIEOS. (c) Olivier Moulin. SPDX-License-Identifier: GPL-3.0-only
"""
import atexit, glob, http.server, os, re, shutil, subprocess, sys, tempfile, threading, time
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import pkg as hostpkg
from qdesk import Desk

cpus, shots, image, src, cmdline = int(sys.argv[1]), sys.argv[2], sys.argv[3], sys.argv[4].rstrip("/"), sys.argv[5:]
arch = os.path.basename(src)
tmp = tempfile.mkdtemp()
atexit.register(shutil.rmtree, tmp, True)
www = os.path.join(tmp, "repo", arch)
shutil.copytree(src, www, ignore=shutil.ignore_patterns("model-large-*"))
for f in glob.glob(os.path.join(os.path.abspath(src), "model-large-*")):      # (1 GB, only read: not copied)
    os.symlink(f, os.path.join(www, os.path.basename(f)))
slow = [0.0]                                      # seconds to wait between pieces of a package

class Server(http.server.SimpleHTTPRequestHandler):
    def __init__(self, *a, **k): super().__init__(*a, directory=tmp, **k)
    def log_message(self, *a): pass
    def copyfile(self, f, out):
        while b := f.read(1 << 20):
            out.write(b)
            time.sleep(slow[0])
srv = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Server)
threading.Thread(target=srv.serve_forever, daemon=True).start()

def published(name): return glob.glob(os.path.join(www, name + "-*.pkg"))[0]
def version(name):
    with open(published(name), "rb") as f: return hostpkg.field(hostpkg.read_manifest(f), "version")

start = time.time()
d = Desk(shots, image, cmdline, tag="pkgs")
d.login(cpus)

def root(cmd, timeout=20):
    """A command on root's serial console -> what it printed."""
    n = len(d.full)
    d.send(cmd)
    end = time.time() + timeout
    while d.full[n:].count(b"root@") < 1 and time.time() < end: d.pump(0.2)
    return d.full[n:].decode(errors="replace")

def listed(name): return re.search(rf"(?m)^{name} +\d", root("pkg list"))

def at(name):
    """Where the window said a widget is -> the screen's pixels."""
    v = d.last(f"packages: at {name} ")
    if v is None: d.fail(f"packages did not say where its {name} is")
    x0, y0 = (int(a) for a in d.last("atlas: dbg window 17 at ").split()[:2])
    x, y = (int(a) for a in v.split()[:2])
    return round((x0 + 2) * 0.75) + x, round((y0 + 4) * 0.75) + y

def press(name): d.click(*at(name)); time.sleep(0.3)

def choose(name):
    """The package alone in the list (the filter), clicked."""
    d.click(*at("filter")); d.keys("ctrl", "a"); d.type_text("\b" + name)
    time.sleep(0.6)
    x, y = at("list")
    d.click(x, y + 37)
    time.sleep(0.5)
    if d.last("packages: chosen ") != name: d.fail(f"{name} is not chosen")
    return d.last("packages: state ")

def menu():
    """The desktop's menu opened -> its entries' names."""
    n = len(d.full)
    v = d.last("atlas: dbg dbmenu at ") or d.fail("the desktop did not log its places")
    d.click_pic(*map(int, v.split()[:2]))
    time.sleep(0.8); d.pump(0.3)
    return {l.split(" ", 4)[4].rsplit(" at ", 1)[0]: tuple(map(int, l.rsplit(" at ", 1)[1].split()))
            for l in d.full[n:].decode(errors="replace").splitlines() if l.startswith("atlas: menu entry ") and " at " in l}

root(f"echo repo http://10.0.2.2:{srv.server_address[1]}/repo > /etc/pkg.conf")
d.type_text("packages -v\n")
d.wait("atlas: window 17 opened by pid", 30)
n = int(d.wait("packages: ready ", 60).split()[-1])
time.sleep(1.0)
if n != len(glob.glob(www + "/*.pkg")): d.fail(f"{n} packages listed")
d.shot("00-packages")
print(f"ok: the repository's {n} packages listed")
m = menu()
if "Packages" not in m or "Python" in m: d.fail(f"the menu: {sorted(m)}")
d.keys("esc")
print("ok: Packages is in the desktop's menu")

if choose("python") != "no": d.fail("python is said to be installed")
v1 = version("python")
press("install")
d.wait("packages: asks Installing python", 10)
d.type_text("wrongpass\n")
d.wait("packages: status That is not root's password.", 20)
d.shot("01-password")
if "no such" not in root("ls /bin/python"): d.fail("installed without root's password")
d.type_text("rootpass1\n")
d.wait(f"packages: done python {v1} installed", 60)
d.wait("packages: ready ", 30)
time.sleep(0.5)
d.shot("02-installed")
if "42" not in root("python -c print(6*7)"): d.fail("python does not run")
if "Python" not in menu(): d.fail("Python is not in the menu")
d.keys("esc")
print("ok: a wrong password refused; python installed, it runs, in the menu at once")

def newer(text):
    """Another version of python published (a file only) -> it."""
    new, p = os.path.join(tmp, "new.py"), os.path.join(tmp, "new.pkg")
    open(new, "w").write(text)
    hostpkg.build(p, "python", v1, ["/src/python"], [(new, "/src/python/new.py", "644")], [], "Python, newer")
    sys.stdout.flush()
    subprocess.run([sys.executable, hostpkg.__file__, "repo", www, p], check=True, stdout=subprocess.DEVNULL)
    return version("python")
v2 = newer("print('newer')\n")
press("refresh"); d.wait("packages: ready ", 30)
if choose("python") != "older": d.fail("the newer version is not seen")
d.shot("03-newer")
press("upgrade"); d.wait("packages: asks Upgrading python", 10)
d.type_text("rootpass1\n")
d.wait(f"packages: done python {v2} installed", 60); d.wait("packages: ready ", 30)
v3 = newer("print('newer still')\n")
press("refresh"); d.wait("packages: ready ", 30)
d.click(*at("filter")); d.keys("ctrl", "a"); d.type_text("\b"); time.sleep(0.8)
d.shot("packages")
press("all"); d.wait("packages: asks Upgrading every package", 10)
d.type_text("rootpass1\n")
d.wait(f"packages: done python {v3} installed", 60); d.wait("packages: ready ", 30)
print("ok: a newer version seen after Refresh, installed by Upgrade; the next one by Upgrade all")

f = published("scriptures"); good = open(f, "rb").read()
b = bytearray(good); b[len(b) // 2] ^= 0x55; open(f, "wb").write(b)
choose("scriptures"); press("install"); d.wait("packages: asks Installing scriptures", 10)
d.type_text("rootpass1\n")
d.wait("packages: failed ", 60); d.wait("packages: ready ", 30)
time.sleep(0.5); d.shot("04-failed")
d.keys("ret")
if "no such" not in root("ls /bin/scriptures"): d.fail("a damaged package left files")
open(f, "wb").write(good)
print("ok: a damaged package: it says why, nothing left")

if choose("python") != "installed": d.fail("python is not said to be installed")
press("remove"); d.wait("packages: asks Removing python", 10)
d.type_text("rootpass1\n")
d.wait("packages: done python removed", 30); d.wait("packages: ready ", 30)
if "no such" not in root("ls /src/python/new.py"): d.fail("python's files are still there")
if "Python" in menu(): d.fail("Python is still in the menu")
d.keys("esc")
print("ok: python removed, gone from the menu")

slow[0] = 0.5                                     # doom: 10 MiB, some 5 s
choose("doom"); press("install"); d.wait("packages: asks Installing doom", 10)
d.type_text("rootpass1\n")
d.wait("auth: root logged in", 20)
time.sleep(2.0)
d.shot("05-progress")
if listed("doom"): d.fail("doom was installed too fast for this check")
d.click_pic(*d.latest("wclose", 17))
d.wait("atlas: window 17 closed", 10)
end = time.time() + 40
while not listed("doom") and time.time() < end: time.sleep(1)
if not listed("doom"): d.fail("the window closed: doom was not installed")
time.sleep(1)
if "packages" in root("ps"): d.fail("packages still runs")
print("ok: the window closed during an installation: it was completed, then the program ended")

slow[0] = 0
root(f"fetch -o /tmp/py.pkg http://10.0.2.2:{srv.server_address[1]}/repo/{arch}/{os.path.basename(published('python'))}")
srv.shutdown(); srv.server_close()
d.type_text("packages -v\n")
d.wait("atlas: window 17 opened by pid", 30)
d.wait("packages: ready, no repository 1", 60)
time.sleep(1.5); d.shot("06-no-repository")
print("ok: no repository: it says so, the installed package is listed")
press("file"); time.sleep(0.6)
d.shot("07-file")
d.keys("tab"); d.type_text("/tmp/py.pkg\n")
d.wait("packages: asks Installing /tmp/py.pkg", 10)
d.type_text("rootpass1\n")
d.wait(f"packages: done python {v3} installed", 60)
print("ok: a package from a file")
print(f"PASS ({time.time() - start:.0f} s)")
