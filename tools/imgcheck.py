#!/usr/bin/env python3
"""Every image has the same (make images-check): the packages asked for, at
the same versions, the same menu entries, songs, models and programs, whatever the
processor; and the programs are the last build's. What only a PC has the hardware for is listed below.

Usage: imgcheck.py SIEFS-TOOL PACKAGE... -- IMAGE...

Part of SIEOS. (c) Olivier Moulin. SPDX-License-Identifier: GPL-3.0-only
"""
import os, struct, subprocess, sys, tempfile

PC = {"acpid", "i2chid", "install", "ipts"}       # ACPI, a laptop's touch pads and screens, the UEFI installer


def siefs_part(path):
    """Where the SieFS file system starts in an image, and its size: GPT, MBR (type 0x5E), or the whole file."""
    with open(path, "rb") as f:
        head = f.read(512 * 34)
        size = os.path.getsize(path)
        if head[512:520] == b"EFI PART":
            at, n, each = struct.unpack_from("<QII", head, 512 + 72)
            f.seek(at * 512)
            parts = [struct.unpack_from("<QQ", f.read(each), 32) for _ in range(n)]
            a, b = max(p for p in parts if p[0])      # (the last one)
            return a * 512, (b - a + 1) * 512
        if head[510:512] == b"\x55\xaa":
            for i in range(4):
                e = head[446 + 16 * i:462 + 16 * i]
                if e[4] == 0x5E:
                    a, n = struct.unpack_from("<II", e, 8)
                    return a * 512, n * 512
        return 0, size


def copy_sparse(src, at, n, dst):
    with open(src, "rb") as f, open(dst, "wb") as o:
        o.truncate(n)
        pos, fd = at, f.fileno()
        while pos < at + n:
            try:
                pos = os.lseek(fd, pos, os.SEEK_DATA)
            except OSError:
                break
            end = min(os.lseek(fd, pos, os.SEEK_HOLE), at + n)
            while pos < end:
                b = os.pread(fd, min(1 << 20, end - pos), pos)
                os.pwrite(o.fileno(), b, pos - at); pos += len(b)


def main():
    tool, rest = sys.argv[1], sys.argv[2:]
    want, images = set(rest[:rest.index("--")]), rest[rest.index("--") + 1:]
    seen, bad = {}, 0
    for img in images:
        at, n = siefs_part(img)
        with tempfile.TemporaryDirectory(dir=os.path.dirname(img)) as tmp:
            fs = img
            if at:
                fs = os.path.join(tmp, "fs"); copy_sparse(img, at, n, fs)

            def ls(d):
                r = subprocess.run([tool, fs, "ls", d], capture_output=True, text=True)
                return {w[-1] for w in map(str.split, r.stdout.splitlines()) if w and w[-1] not in (".", "..")} if not r.returncode else set()
            def version(p):
                r = subprocess.run([tool, fs, "cat", "/etc/pkg/" + p], capture_output=True, text=True).stdout
                return next((x[8:] for x in r.splitlines() if x.startswith("version ")), "?")
            pkgs = ls("/etc/pkg")
            seen[img] = {"packages": {f"{p} {version(p)}" for p in pkgs}, "programs": ls("/bin") - PC,
                         "menu": ls("/etc/apps"), "songs": ls("/lib/music/songs"), "fonts": ls("/lib/fonts"),
                         "models": ls("/models")}
            for p in sorted(want - pkgs):
                print(f"imgcheck: {img}: no package {p}"); bad = 1
            built = os.path.join(os.path.dirname(img), "rootfs/bin")   # the programs: the last build's
            for p in sorted(os.listdir(built)):
                if os.path.islink(os.path.join(built, p)):
                    continue
                with open(os.path.join(built, p), "rb") as f:
                    if f.read() != subprocess.run([tool, fs, "cat", "/bin/" + p], capture_output=True).stdout:
                        print(f"imgcheck: {img}: /bin/{p} is not the one last built"); bad = 1
    first = images[0]
    for img in images[1:]:
        for what, has in seen[img].items():
            for x in sorted(seen[first][what] ^ has):
                print(f"imgcheck: {what}: {x}: in {first if x in seen[first][what] else img}, not in {img if x in seen[first][what] else first}"); bad = 1
    if bad:
        sys.exit("imgcheck: the images differ (make images makes them all the same)")
    print(f"imgcheck: {len(images)} images, all with the same {len(seen[first]['packages'])} packages, {len(seen[first]['programs'])} programs, "
          f"{len(seen[first]['menu'])} menu entries and {len(seen[first]['songs'])} files of songs")


main()
