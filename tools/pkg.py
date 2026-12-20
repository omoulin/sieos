#!/usr/bin/env python3
"""SIEOS's add-on packages on the host (docs/packages.md): make one, show
one, install one into a SieFS image (make usb PKGS=..., newdisk, sdcard;
the tests' disks). On SIEOS, /bin/pkg (user/pkg) reads the same format.

A package is a text manifest, then the files' data:
    SIEOS-PKG 1
    name web
    version 20261018
    size 92345678                   (the bytes it installs)
    summary The web browser         (one line, for pkg search; optional)
    replaces NAME                   (a package that goes once this one is installed, and
                                    the other way round; optional)
    dir /usr/libexec/wpe-webkit-2.0 (made if missing, in this order)
    file 755 90015184 SHA256 /bin/web
    link /bin/web /usr/libexec/wpe-webkit-2.0/WPEWebProcess
    end
Then each file's data in the manifest's order, in pieces of 1 MiB (the last
one shorter): a 4-byte little-endian header, the piece's stored length,
bit 31 set when it is stored as is, else a zlib stream of the piece.
SHA256 is the hex SHA-256 of the file's content. An installed package is
recorded in /etc/pkg/NAME: its manifest, with only the "dir" lines of the
directories it made (so that removing it is exact).

The repository (make repo: repo/ARCH, served as https://www.sieos.org/repo/ARCH)
is the package files, NAME-VERSION.pkg, and their index, packages.txt:
    SIEOS-REPO 1
    pkg NAME VERSION SIZE FILESIZE SHA256 FILE SUMMARY
    end
SIZE: the bytes it installs; FILESIZE and SHA256: the package file's. `repo`
publishes packages there: one with the published one's content (its version
apart) changes nothing; other content gets a version above the published one
(".1" added if needed) and replaces it. Every package there is then checked
and the index written again.

Usage:
  pkg.py build OUT NAME VERSION [--summary TEXT] [--replaces NAME]... [--dir D]... [--file SRC DST MODE]... [--link TARGET DST]...
  pkg.py show PKG
  pkg.py install SIEFS-TOOL IMAGE PKG...
  pkg.py repo DIR [PKG...]

Part of SIEOS. (c) Olivier Moulin. SPDX-License-Identifier: GPL-3.0-only
"""
import glob, hashlib, io, os, re, struct, subprocess, sys, tempfile, zlib

PIECE = 1 << 20
MAGIC = "SIEOS-PKG 1"


def build(out, name, version, dirs, files, links, summary="", replaces=()):
    lines = [MAGIC, f"name {name}", f"version {version}",
             f"size {sum(os.path.getsize(s) for s, _, _ in files)}"]
    lines += [f"summary {summary}"] if summary else []
    lines += [f"replaces {r}" for r in replaces]
    lines += [f"dir {d}" for d in dirs]
    for src, dst, mode in files:
        h = hashlib.sha256(open(src, "rb").read()).hexdigest()
        lines.append(f"file {mode} {os.path.getsize(src)} {h} {dst}")
    lines += [f"link {t} {d}" for t, d in links]
    tmp = out + ".part"
    with open(tmp, "wb") as f:
        f.write(("\n".join(lines) + "\nend\n").encode())
        for src, _, _ in files:
            with open(src, "rb") as s:
                stored = 0                       # (4 pieces in a row that do not shrink: the rest is stored as is)
                while piece := s.read(PIECE):
                    z = zlib.compress(piece, 9) if stored < 4 else piece
                    if len(z) < len(piece) * 15 // 16:
                        f.write(struct.pack("<I", len(z)) + z); stored = 0
                    else:
                        f.write(struct.pack("<I", len(piece) | 1 << 31) + piece); stored += 1
    os.replace(tmp, out)


def read_manifest(f):
    """-> (the manifest's lines, without 'end'), the file positioned at the data."""
    lines = []
    while True:
        ln = f.readline().decode().rstrip("\n")
        if not ln and not lines:
            sys.exit("pkg: empty file")
        if ln == "end":
            break
        lines.append(ln)
        if len(lines) == 1 and ln != MAGIC:
            sys.exit("pkg: not a SIEOS package")
    return lines


def field(lines, key):
    return next((ln.split(" ", 1)[1] for ln in lines if ln.startswith(key + " ")), "")


def size(path):
    """The bytes a package installs (mkusb.py sizes its image with it)."""
    with open(path, "rb") as f:
        return int(field(read_manifest(f), "size") or 0)


def extract(f, nbytes, out):
    """One file's pieces from f into out -> its SHA-256 (hex)."""
    h = hashlib.sha256()
    while nbytes > 0:
        n, = struct.unpack("<I", f.read(4))
        d = f.read(n & 0x7FFFFFFF)
        if not n >> 31:
            d = zlib.decompress(d)
        h.update(d); out.write(d)
        nbytes -= len(d)
    return h.hexdigest()


def sha256(path):
    with open(path, "rb") as f:
        return hashlib.file_digest(f, "sha256").hexdigest()


def install(tool, image, path):
    def siefs(*a, check=True):
        return subprocess.run([tool, image, *a], check=check, stdout=subprocess.DEVNULL,
                              stderr=subprocess.DEVNULL).returncode == 0
    with open(path, "rb") as f, tempfile.TemporaryDirectory() as tmp:
        lines = read_manifest(f)
        name = field(lines, "name")
        record = []
        old = subprocess.run([tool, image, "cat", "/etc/pkg/" + name], capture_output=True, text=True)
        new = {ln.split(" ")[-1] for ln in lines if ln.startswith(("file ", "link "))}
        for ln in old.stdout.splitlines() if not old.returncode else []:    # what only the version before had
            if ln.startswith(("file ", "link ")) and ln.split(" ")[-1] not in new:
                siefs("rm", ln.split(" ")[-1], check=False)
        for ln in lines:
            w = ln.split(" ")
            if w[0] == "dir":
                if not siefs("stat", w[1], check=False):
                    siefs("mkdir", w[1]); record.append(ln)
            elif w[0] == "file":
                mode, nbytes, sha, dst = w[1], int(w[2]), w[3], w[4]
                t = os.path.join(tmp, "f")
                with open(t, "wb") as o:
                    if extract(f, nbytes, o) != sha:
                        sys.exit(f"pkg: {path}: {dst}: bad SHA-256")
                have = os.path.join(tmp, "have")     # (a model already there: not written again)
                if not (nbytes > 64 << 20 and siefs("get", dst, have, check=False) and sha256(have) == sha):
                    siefs("put", t, dst)
                siefs("chmod", mode, dst); record.append(ln)
            elif w[0] == "link":
                siefs("rm", w[2], check=False); siefs("symlink", w[1], w[2]); record.append(ln)
            else:
                record.append(ln)
        rec = os.path.join(tmp, "record")
        open(rec, "w").write("\n".join(record) + "\nend\n")
        siefs("mkdir", "/etc/pkg", check=False)
        siefs("put", rec, "/etc/pkg/" + name)
        # the packages it replaces, or that replaced it, go (as user/pkg/pkg.c does)
        r = subprocess.run([tool, image, "ls", "/etc/pkg"], capture_output=True, text=True).stdout
        for o in {w[-1] for w in map(str.split, r.splitlines()) if w} - {".", "..", name}:
            m = subprocess.run([tool, image, "cat", "/etc/pkg/" + o], capture_output=True, text=True).stdout.splitlines()
            if f"replaces {o}" in lines or f"replaces {name}" in m:
                for ln in m:
                    if ln.startswith(("file ", "link ")) and ln.split(" ")[-1] not in new:
                        siefs("rm", ln.split(" ")[-1], check=False)
                siefs("rm", "/etc/pkg/" + o)
                print(f"pkg: {o} removed: {name} replaces it")
    print(f"pkg: {name} {field(lines, 'version')} installed on {image}")


def vkey(v):
    """A version's numbers, compared in order (as user/pkg/pkg.c does)."""
    k = [int(x) for x in re.findall(r"[0-9]+", v)]
    while k and not k[-1]:
        k.pop()
    return k


def content(lines):
    return [ln for ln in lines if not ln.startswith("version ")]


class Null(io.RawIOBase):
    def write(self, b): return len(b)


def check(path):
    """Every file's data read and its SHA-256 compared -> the manifest."""
    with open(path, "rb") as f:
        lines = read_manifest(f)
        for ln in lines:
            w = ln.split(" ")
            if w[0] == "file" and extract(f, int(w[2]), Null()) != w[3]:
                sys.exit(f"pkg: {path}: {w[4]}: bad SHA-256")
        if f.read(1):
            sys.exit(f"pkg: {path}: more data than its manifest says")
    return lines


def repo(d, pkgs):
    os.makedirs(d, exist_ok=True)
    there = {}                                   # name -> (path, manifest), the newest if several
    def scan():
        there.clear()
        for p in sorted(glob.glob(os.path.join(d, "*.pkg"))):
            m = check(p); n = field(m, "name")
            if n not in there or vkey(field(m, "version")) > vkey(field(there[n][1], "version")):
                there[n] = (p, m)
    scan()
    for path in pkgs:
        new = check(path)
        name, ver = field(new, "name"), field(new, "version")
        if not re.fullmatch(r"[A-Za-z0-9][A-Za-z0-9._+-]*", name) or not re.fullmatch(r"[0-9][A-Za-z0-9._+-]*", ver):
            sys.exit(f"pkg: {path}: a name or version the index cannot hold: {name!r} {ver!r}")
        old = there.get(name)
        if old and content(old[1]) == content(new):
            print(f"repo: {name} {field(old[1], 'version')}: the same, kept")
            continue
        if old and vkey(ver) <= vkey(field(old[1], "version")):
            k = vkey(field(old[1], "version"))
            ver = ".".join(map(str, [k[0], (k[1] if len(k) > 1 else 0) + 1]))
        out = os.path.join(d, f"{name}-{ver}.pkg")
        with open(path, "rb") as f, open(out + ".part", "wb") as o:
            read_manifest(f)
            o.write(("\n".join(f"version {ver}" if ln.startswith("version ") else ln for ln in new) + "\nend\n").encode())
            while b := f.read(PIECE):
                o.write(b)
        os.replace(out + ".part", out)
        if old:
            os.remove(old[0])
        print(f"repo: {name} {ver}: published" + (f" (was {field(old[1], 'version')})" if old else ""))
    scan()
    try:
        with open(os.path.join(d, "packages.txt")) as f:
            for n in {ln.split(" ")[1] for ln in f if ln.startswith("pkg ")} - set(there):
                print(f"repo: {n}: in the index but its file is not in {d}: taken out (the models are not in git: make REPOPKGS=\"model model-large\" repo)")
    except FileNotFoundError:
        pass
    idx = ["SIEOS-REPO 1"]
    for name, (p, m) in sorted(there.items()):
        h = hashlib.sha256()
        with open(p, "rb") as f:
            while b := f.read(PIECE):
                h.update(b)
        idx.append(f"pkg {name} {field(m, 'version')} {field(m, 'size')} {os.path.getsize(p)} {h.hexdigest()} "
                   f"{os.path.basename(p)} {field(m, 'summary')}".rstrip())
    tmp = os.path.join(d, "packages.txt.part")
    with open(tmp, "w") as f:
        f.write("\n".join(idx) + "\nend\n")
    os.replace(tmp, os.path.join(d, "packages.txt"))
    print(f"repo: {d}/packages.txt: {len(there)} packages")


def main():
    a = sys.argv[1:]
    if a and a[0] == "build" and len(a) >= 4:
        dirs, files, links, reps, summary, i = [], [], [], [], "", 4
        while i < len(a):
            if a[i] == "--dir": dirs.append(a[i + 1]); i += 2
            elif a[i] == "--file": files.append((a[i + 1], a[i + 2], a[i + 3])); i += 4
            elif a[i] == "--summary": summary = a[i + 1]; i += 2
            elif a[i] == "--replaces": reps.append(a[i + 1]); i += 2
            elif a[i] == "--link": links.append((a[i + 1], a[i + 2])); i += 3
            else: sys.exit(f"pkg: unknown option {a[i]}")
        build(a[1], a[2], a[3], dirs, files, links, summary, reps)
    elif a and a[0] == "show" and len(a) == 2:
        with open(a[1], "rb") as f:
            print("\n".join(read_manifest(f)))
    elif a and a[0] == "install" and len(a) >= 4:
        for p in a[3:]:
            install(a[1], a[2], p)
    elif a and a[0] == "repo" and len(a) >= 2:
        repo(a[1], a[2:])
    else:
        sys.exit(__doc__.split("Usage:")[1].split("Part of")[0].rstrip())


if __name__ == "__main__":
    main()
