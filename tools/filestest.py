#!/usr/bin/env python3
"""The files test: boot SIEOS (first-start setup on a fresh disk), log in as
a user, and drive /bin/files against servers on the host: FTP
(tools/ftpserver.py, one with MLSD and EPSV, one with only LIST and PASV)
and SMB2 (tools/smbserver.py: NTLMv2 checked, every message signed). Files
go both ways and between the servers, and come back to the host, where
they are compared byte for byte; folders are made, renamed, copied whole
and removed; wrong passwords are refused, a missing one asked for, a saved
place used.

Usage: filestest.py <cpus> <disk image> <qemu command line...> (see make files-test).

Part of SIEOS. (c) Olivier Moulin. SPDX-License-Identifier: GPL-3.0-only
"""
import atexit, os, select, shutil, subprocess, sys, tempfile, time
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import ftpserver, qserial, smbserver
SLOW = float(os.environ.get("SIEOS_SLOW", "1"))

cpus, image, cmdline = int(sys.argv[1]), sys.argv[2], sys.argv[3:]
copy = image + ".files"
shutil.copyfile(image, copy)
atexit.register(lambda: os.path.exists(copy) and os.remove(copy))
cmdline = [a.replace(image, copy) if a.startswith("file=") else a for a in cmdline]

top = tempfile.mkdtemp()
atexit.register(shutil.rmtree, top, True)
def folder(*p):
    d = os.path.join(top, *p)
    os.makedirs(d, exist_ok=True)
    return d
ftp1, ftp2, smbd = folder("ftp1"), folder("ftp2"), folder("smb", "docs")
big = os.urandom(3 << 20 | 12345)                     # (not a multiple of any block)
open(os.path.join(ftp1, "big.bin"), "wb").write(big)
open(os.path.join(ftp1, "hello.txt"), "w").write("hello over FTP\n")
os.makedirs(os.path.join(ftp1, "tree", "deeper"))
open(os.path.join(ftp1, "tree", "one.txt"), "w").write("one\n")
open(os.path.join(ftp1, "tree", "deeper", "two.txt"), "w").write("two\n")
open(os.path.join(ftp2, "plain.txt"), "w").write("listed by LIST\n")
os.makedirs(os.path.join(ftp2, "a folder"))
open(os.path.join(smbd, "hello.txt"), "w").write("hello over SMB\n")
sbig = os.urandom(2 << 20 | 777)
open(os.path.join(smbd, "sbig.bin"), "wb").write(sbig)
folder("smb", "docs", "Été")                          # (a name beyond ASCII)

F1 = ftpserver.start(ftp1, "bob", "ftp-secret").port
F2 = ftpserver.start(ftp2, "bob", "ftp-secret", anon=True, mlsd=False, epsv=False).port
smb = smbserver.start({"docs": smbd}, "carol", "smb pass 1", domain="TESTDOM")
S = smb.port
FU, FA, SU = f"ftp://bob@10.0.2.2:{F1}", f"ftp://10.0.2.2:{F2}", f"smb://carol@10.0.2.2:{S}"

qemu, out, prompt, log = None, b"", "$ ", []

def expect(text, timeout=30):
    timeout *= SLOW
    global out
    end = time.time() + timeout
    while text.encode() not in out:
        left = end - time.time()
        if left <= 0 or qemu.poll() is not None:
            qemu.kill()
            sys.exit(f"FAIL: waiting for {text!r}\n--- output ---\n{(b''.join(log[-6:]) + out).decode(errors='replace')[-3000:]}"
                     + (f"\n--- the SMB server refused ---\n" + "\n".join(smb.bad) if smb.bad else ""))
        if select.select([qemu.stdout], [], [], left)[0]:
            out += qemu.stdout.read1(4096)
    i = out.index(text.encode())
    seen = out[:i + len(text)]
    log.append(seen)
    out = out[i + len(text):]
    return seen.decode(errors="replace")

def send(line):
    qserial.type_line(qemu, line)

def check(cmd, *answers, timeout=30, absent=()):
    send(cmd)
    seen = ""
    for a in answers: seen += expect(a, timeout)
    seen += expect(prompt, timeout)
    for a in absent:
        if a in seen: sys.exit(f"FAIL: {cmd}: {a!r} should not be there\n{seen}")
    print(f"ok: {cmd}")
    return seen

def same(path, data, what):
    got = open(path, "rb").read() if os.path.exists(path) else None
    if got != data:
        sys.exit(f"FAIL: {what}: {path} differs ({len(got) if got is not None else 'missing'} bytes, {len(data)} wanted)")
    print(f"ok: {what}: {len(data)} bytes, the same")

qemu = subprocess.Popen(cmdline, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
expect("first start")
for p in ("New password", "Again: "): expect(p); send("rootpass1")
expect("user name"); send("alice")
expect("full name"); send("Alice Example")
for p in ("New password", "Again: "): expect(p); send("alicepass1")
expect("You can log in now")
expect("login: "); send("alice"); expect("Password: "); send("alicepass1"); expect(prompt)
print("ok: logged in as alice")

# FTP: a password asked for (the place has a user, no password), then kept for the next commands? No: each
# command is a new program; a saved place gives it.
send(f"files ls {FU}/"); expect("password for bob@10.0.2.2: "); send("ftp-secret")
seen = expect(prompt, 30)
for w in ("f\t15\t", "hello.txt", "d\t0\t", "tree", "big.bin"):
    if w not in seen: sys.exit(f"FAIL: ftp ls: no {w!r}\n{seen}")
print("ok: ftp ls (MLSD, EPSV), the password asked")
check(f"files ls ftp://bob:wrong@10.0.2.2:{F1}/", "error:", "Login incorrect")
check(f"files save work ftp://bob:ftp-secret@10.0.2.2:{F1}/")
check("files places", "work\tftp://bob@10.0.2.2:" + str(F1) + "/\tsaved")
check(f"files stat {FU}/big.bin", f"f\t{len(big)}\t")
check(f"files cp {FU}/big.bin ~/big.bin", timeout=120)
check(f"files cp ~/big.bin {FU}/back.bin", timeout=120)
same(os.path.join(ftp1, "back.bin"), big, "ftp: down, then up")
check(f"files cp {FU}/tree ~/", timeout=60)
check("files ls ~/tree/deeper", "two.txt")
check(f"files mkdir {FU}/made", absent=("error",))
check(f"files mv {FU}/back.bin {FU}/made/moved.bin", absent=("error",))
if not os.path.exists(os.path.join(ftp1, "made", "moved.bin")) or os.path.exists(os.path.join(ftp1, "back.bin")):
    sys.exit("FAIL: ftp mv (RNFR/RNTO)")
print("ok: ftp mv is a rename on the server")
check(f"files rm {FU}/made", "error:", "a folder (rm -r)")
check(f"files rm -r {FU}/made", absent=("error",))
if os.path.exists(os.path.join(ftp1, "made")): sys.exit("FAIL: ftp rm -r")
check(f"files cat {FU}/hello.txt", "hello over FTP")
# The second server: anonymous, LIST and PASV only
seen = check(f"files ls {FA}/", "a folder", "plain.txt")
if "d\t0\t" not in seen or "f\t15\t" not in seen: sys.exit(f"FAIL: LIST parsed wrong\n{seen}")
check(f"files cp ~/tree {FA}/", timeout=60, absent=("error",))
same(os.path.join(ftp2, "tree", "deeper", "two.txt"), b"two\n", "ftp (PASV, anonymous): a folder up")

# SMB: the server's shares, then files
check(f"files ls smb://carol:wrong@10.0.2.2:{S}/", "error:", "wrong user name or password")
smb.bad.clear()
send(f"files ls {SU}/"); expect("password for carol@10.0.2.2: "); send("smb pass 1")
seen = expect(prompt, 30)
if "d\t0\t0\tdocs" not in seen or "IPC$" in seen: sys.exit(f"FAIL: smb share list\n{seen}")
print("ok: smb: the server's shares (srvsvc), the password asked")
check(f"files save smb smb://carol:smb%20pass%201@10.0.2.2:{S}/docs")
seen = check(f"files ls {SU}/docs", "hello.txt", "sbig.bin", "Été")
check(f"files cp {SU}/docs/sbig.bin ~/", timeout=120, absent=("error",))
check(f"files cp ~/sbig.bin {SU}/docs/Été/up.bin", timeout=120, absent=("error",))
same(os.path.join(smbd, "Été", "up.bin"), sbig, "smb: down, then up (into a folder named Été)")
check(f"files cp ~/tree {SU}/docs/", timeout=60, absent=("error",))
same(os.path.join(smbd, "tree", "one.txt"), b"one\n", "smb: a folder up")
check(f"files mv {SU}/docs/tree {SU}/docs/renamed", absent=("error",))
if not os.path.isdir(os.path.join(smbd, "renamed", "deeper")): sys.exit("FAIL: smb rename")
print("ok: smb mv is a rename on the server")
check(f"files mv {SU}/docs/renamed/one.txt {FU}/from-smb.txt", absent=("error",))
same(os.path.join(ftp1, "from-smb.txt"), b"one\n", "smb -> ftp: moved")
if os.path.exists(os.path.join(smbd, "renamed", "one.txt")): sys.exit("FAIL: the move left the file on the SMB server")
check(f"files cp {FU}/big.bin {SU}/docs/fromftp.bin", timeout=180, absent=("error",))
same(os.path.join(smbd, "fromftp.bin"), big, "ftp -> smb: copied")
check(f"files cp -n {FU}/hello.txt {SU}/docs/hello.txt", absent=("error",))
same(os.path.join(smbd, "hello.txt"), b"hello over SMB\n", "cp -n: what is there is kept")
check(f"files rm -r {SU}/docs/renamed {SU}/docs/fromftp.bin", absent=("error",))
if os.path.exists(os.path.join(smbd, "renamed")) or os.path.exists(os.path.join(smbd, "fromftp.bin")): sys.exit("FAIL: smb rm -r")
check(f"files stat {SU}/docs/nothing", "error:", "no such file")
check("files forget work")
check("files places", "smb\t", absent=("work",))
check("ls -l .files", "rw-------")
if smb.bad: sys.exit("FAIL: the SMB server refused: " + "; ".join(smb.bad))
print("ok: the SMB server saw every request signed, the NTLMv2 proof and both MICs right")

check("sync")
send("exit")
expect("login: ")
send("root"); expect("Password: "); send("rootpass1"); expect("# ")
send("poweroff")
qemu.wait(SLOW * 20)
print("PASS")
