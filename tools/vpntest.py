#!/usr/bin/env python3
"""The VPN test: /bin/vpn against real servers. The script runs in a user
and network namespace of its own (unshare -Urn: no root needed), where it
makes a WireGuard interface (the Linux kernel's) and starts OpenVPN servers
(the openvpn program; one on UDP with tls-crypt and certificates, one on
TCP with tls-auth and a user name and password), then QEMU, whose user
network reaches them at 10.0.2.2. Behind each tunnel a web server answers
with the address it sees (the tunnel's when SIEOS goes through it) and a
DNS server names it, so the test sees the packets go through the tunnel,
names resolved by the tunnel's DNS, and a download of several megabytes
arrive whole; then the tunnel goes down and the same address is reached
the ordinary way.

openvpn: from $PATH, else build/host/vpn (apt-get download openvpn
libpkcs11-helper1t64, unpacked there); without it, the OpenVPN part says
SKIP.

$VPNTEST_LOGS: a folder where the servers' logs are kept.
Three parts, each with its own namespace, servers and QEMU, run at the same
time: wg, udp and tcp ($VPNTEST_PART: only that one).

Usage: vpntest.py <cpus> <disk image> <qemu command line...> (see make vpn-test).

Part of SIEOS. (c) Olivier Moulin. SPDX-License-Identifier: GPL-3.0-only
"""
import atexit, hashlib, http.server, os, select, shutil, socket, socketserver, struct, subprocess, sys, tempfile, threading, time

PARTS = ("wg", "udp", "tcp")
part = os.environ.get("VPNTEST_PART")
if not part:                                                 # all of them, side by side
    runs = []
    for p in PARTS:
        f = tempfile.TemporaryFile("w+")
        runs.append((p, f, subprocess.Popen([sys.executable] + sys.argv, env=dict(os.environ, VPNTEST_PART=p),
                                            stdin=subprocess.DEVNULL, stdout=f, stderr=subprocess.STDOUT)))
    bad = []
    for p, f, r in runs:
        if r.wait(): bad.append(p)
        f.seek(0)
        print(f"--- {p}\n{f.read()}", end="", flush=True)
    sys.exit(f"FAIL: {' '.join(bad)}" if bad else print("PASS: all parts"))
if part not in PARTS: sys.exit(f"vpntest: no part {part}")
if not os.environ.get("VPNTEST_NS"):    # into a namespace of our own
    os.environ["VPNTEST_NS"] = "1"
    os.execvp("unshare", ["unshare", "-Urn", "--", sys.executable] + sys.argv)

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import qserial
SLOW = float(os.environ.get("SIEOS_SLOW", "1"))
here = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))

cpus, image, cmdline = int(sys.argv[1]), sys.argv[2], sys.argv[3:]
copy = f"{image}.vpn-{part}"
shutil.copyfile(image, copy)
atexit.register(lambda: os.path.exists(copy) and os.remove(copy))
cmdline = [a.replace(image, copy) if a.startswith("file=") else a for a in cmdline]
top = tempfile.mkdtemp()
atexit.register(shutil.rmtree, top, True)
logs = os.environ.get("VPNTEST_LOGS")                        # a folder to keep the servers' logs in
if logs: atexit.register(lambda: [shutil.copy(f"{top}/{n}.log", f"{logs}/{part}-{n}.log") for n in ("udp", "tcp") if os.path.exists(f"{top}/{n}.log")])
procs = []
atexit.register(lambda: [p.kill() for p in procs])

def sh(*cmd, **kw):
    return subprocess.run(cmd, check=True, capture_output=True, text=True, **kw).stdout

sh("ip", "link", "set", "lo", "up")

# ---- Web and DNS servers behind the tunnels: the address they see, names under .vpn.test
big = os.urandom(4 << 20 | 4321)
class Web(http.server.BaseHTTPRequestHandler):
    def do_GET(self):
        body = big if self.path == "/big" else f"you are {self.client_address[0]}\n".encode()
        self.send_response(200)
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)
    def log_message(self, *a): pass
class TWeb(socketserver.ThreadingMixIn, http.server.HTTPServer):
    daemon_threads = True
    allow_reuse_address = True

def dns(addr, answer):
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    s.bind((addr, 53))
    def serve():
        while True:
            q, who = s.recvfrom(512)
            i, labels = 12, []
            while q[i]: labels.append(q[i + 1:i + 1 + q[i]].decode()); i += 1 + q[i]
            qend = i + 5
            name = ".".join(labels)
            ok = name.endswith("vpn.test") and q[i + 1:i + 3] == b"\0\1"
            r = q[:2] + (b"\x81\x80" if ok else b"\x81\x83") + q[4:6] + (b"\0\1" if ok else b"\0\0") + b"\0\0\0\0" + q[12:qend]
            if ok: r += b"\xc0\x0c\0\1\0\1\0\0\0\x3c\0\4" + socket.inet_aton(answer)
            s.sendto(r, who)
    threading.Thread(target=serve, daemon=True).start()

def behind(addr):
    w = TWeb((addr, 8080), Web)
    threading.Thread(target=w.serve_forever, daemon=True).start()
    dns(addr, addr)

# ---- The files SIEOS fetches (its configurations), from 127.0.0.1 (10.0.2.2 for QEMU)
files = {}
class Files(http.server.BaseHTTPRequestHandler):
    def do_GET(self):
        body = files.get(self.path.lstrip("/"))
        self.send_response(200 if body is not None else 404)
        self.send_header("Content-Length", str(len(body or b"")))
        self.end_headers()
        self.wfile.write(body or b"")
    def log_message(self, *a): pass
fsrv = TWeb(("127.0.0.1", 0), Files)
threading.Thread(target=fsrv.serve_forever, daemon=True).start()
FP = fsrv.server_address[1]

# ---- WireGuard: the kernel's, on wg0 (10.9.0.1/24), listening on 51820
def wgkey():
    priv = sh("wg", "genkey").strip()
    return priv, sh("wg", "pubkey", input=priv).strip()
spriv, spub = wgkey()
cpriv, cpub = wgkey()
psk = sh("wg", "genpsk").strip()
open(f"{top}/s.key", "w").write(spriv + "\n")
open(f"{top}/psk", "w").write(psk + "\n")
sh("ip", "link", "add", "wg0", "type", "wireguard")
sh("wg", "set", "wg0", "listen-port", "51820", "private-key", f"{top}/s.key",
   "peer", cpub, "preshared-key", f"{top}/psk", "allowed-ips", "10.9.0.2/32")
sh("ip", "addr", "add", "10.9.0.1/24", "dev", "wg0")
sh("ip", "link", "set", "wg0", "up")
behind("10.9.0.1")
files["office.conf"] = f"""# a wg-quick file, as a server's administrator hands it out
[Interface]
PrivateKey = {cpriv}
Address = 10.9.0.2/24, fd00::2/64
DNS = 10.9.0.1

[Peer]
PublicKey = {spub}
PresharedKey = {psk}
Endpoint = 10.0.2.2:51820
AllowedIPs = 10.9.0.0/24
PersistentKeepalive = 15
""".encode()
_, wrongpub = wgkey()
files["wrong.conf"] = files["office.conf"].replace(spub.encode(), wrongpub.encode())

# ---- OpenVPN: a CA, the server's certificate, two clients' (EC, RSA); two servers
ovpn = shutil.which("openvpn") or os.path.join(here, "build/host/vpn/usr/sbin/openvpn")
ovenv = dict(os.environ, LD_LIBRARY_PATH=os.path.join(here, "build/host/vpn/usr/lib/x86_64-linux-gnu"))
have_ovpn = os.path.exists(ovpn)
pki = f"{top}/pki"
def ossl(*a): sh("openssl", *a, cwd=pki)
def cert(name, keyargs, cn, eku):
    ossl("req", "-new", "-newkey", *keyargs, "-nodes", "-keyout", f"{name}.key", "-out", f"{name}.csr", "-subj", f"/CN={cn}")
    open(f"{pki}/{name}.ext", "w").write(f"basicConstraints=CA:FALSE\nextendedKeyUsage={eku}\nkeyUsage=digitalSignature,keyEncipherment\n")
    ossl("x509", "-req", "-in", f"{name}.csr", "-CA", "ca.crt", "-CAkey", "ca.key", "-CAcreateserial", "-days", "30",
         "-out", f"{name}.crt", "-extfile", f"{name}.ext")
if have_ovpn:
    os.makedirs(pki)
    ossl("req", "-x509", "-newkey", "ec", "-pkeyopt", "ec_paramgen_curve:P-256", "-nodes", "-keyout", "ca.key",
         "-out", "ca.crt", "-days", "30", "-subj", "/CN=Test VPN CA")
    cert("server", ("ec", "-pkeyopt", "ec_paramgen_curve:P-256"), "vpn-server", "serverAuth")
    cert("ec", ("ec", "-pkeyopt", "ec_paramgen_curve:P-256"), "client-ec", "clientAuth")
    cert("rsa", ("rsa:2048",), "client-rsa", "clientAuth")
    for k in ("ta", "ta2"): subprocess.run([ovpn, "--genkey", "secret", f"{pki}/{k}.key"], env=ovenv, check=True)
    open(f"{pki}/check.sh", "w").write('#!/bin/sh\n[ "$(sed -n 1p "$1")" = bob ] && [ "$(sed -n 2p "$1")" = "tunnel pass" ]\n')
    os.chmod(f"{pki}/check.sh", 0o755)
    common = f"dev-type tun\nca {pki}/ca.crt\ncert {pki}/server.crt\nkey {pki}/server.key\ndh none\nkeepalive 10 60\nverb 4\n"
    open(f"{top}/udp.conf", "w").write(common + f"""dev tun1\nproto udp4\nport 1194\ntls-crypt {pki}/ta.key
topology subnet\nserver 10.8.0.0 255.255.255.0\npush "dhcp-option DNS 10.8.0.1"
data-ciphers AES-256-GCM:CHACHA20-POLY1305\n""")
    open(f"{top}/tcp.conf", "w").write(common + f"""dev tun2\nproto tcp4-server\nport 1195\ntls-auth {pki}/ta2.key 0\nauth SHA256
tls-version-max 1.2\ntopology net30\nserver 10.8.1.0 255.255.255.0\npush "redirect-gateway def1"
push "dhcp-option DNS 10.8.1.1"\ndata-ciphers CHACHA20-POLY1305\nscript-security 2
auth-user-pass-verify {pki}/check.sh via-file\nreneg-sec 20\n""")
    ologs = {}
    for name in ("udp", "tcp"):
        ologs[name] = open(f"{top}/{name}.log", "w+")
        procs.append(subprocess.Popen([ovpn, "--config", f"{top}/{name}.conf"], env=ovenv, stdout=ologs[name], stderr=subprocess.STDOUT, cwd=top))
    for name in ("udp", "tcp"):
        end = time.time() + 20
        while "Initialization Sequence Completed" not in open(f"{top}/{name}.log").read():
            if time.time() > end: sys.exit(f"FAIL: openvpn ({name}) did not start\n" + open(f"{top}/{name}.log").read()[-2000:])
            time.sleep(0.2)
    behind("10.8.0.1")
    behind("10.8.1.1")
    rd = lambda f: open(f"{pki}/{f}").read()
    for f in ("ca.crt", "ec.crt", "ec.key", "ta.key"): files[f] = rd(f).encode()
    files["udp.ovpn"] = b"""# files beside it, as an administrator often hands them out
client
dev tun
proto udp
remote 10.0.2.2 1194
nobind
persist-key
remote-cert-tls server
verify-x509-name vpn-server name
ca ca.crt
cert ec.crt
key ec.key
tls-crypt ta.key
verb 3
"""
    files["rsa.ovpn"] = f"""client\ndev tun\nremote 10.0.2.2 1194 udp\nremote-cert-tls server
verify-x509-name "C=XX, CN=vpn-server"
<ca>\n{rd("ca.crt")}</ca>\n<cert>\n{rd("rsa.crt")}</cert>\n<key>\n{rd("rsa.key")}</key>\n<tls-crypt>\n{rd("ta.key")}</tls-crypt>\n""".encode()
    files["tcp.ovpn"] = f"""client\ndev tun\nproto tcp-client\nremote 10.0.2.2 1195\nremote-cert-tls server\nauth SHA256
auth-user-pass\nkey-direction 1
<ca>\n{rd("ca.crt")}</ca>\n<cert>\n{rd("rsa.crt")}</cert>\n<key>\n{rd("rsa.key")}</key>\n<tls-auth>\n{rd("ta2.key")}</tls-auth>\n""".encode()
    files["wrongname.ovpn"] = files["rsa.ovpn"].replace(b"CN=vpn-server", b"CN=another")

# ---- SIEOS
qemu, out, log = None, b"", []
prompt = "# "

def expect(text, timeout=30):
    timeout *= SLOW
    global out
    end = time.time() + timeout
    while text.encode() not in out:
        left = end - time.time()
        if left <= 0 or qemu.poll() is not None:
            qemu.kill()
            logs = "".join(f"\n--- openvpn {n} ---\n" + open(f"{top}/{n}.log").read()[-2500:]
                           for n in ("udp", "tcp") if os.path.exists(f"{top}/{n}.log"))
            sys.exit(f"FAIL: waiting for {text!r}\n--- output ---\n{(b''.join(log[-6:]) + out).decode(errors='replace')[-3000:]}{logs}")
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

qemu = subprocess.Popen(cmdline, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
procs.append(qemu)
expect("first start")
for p in ("New password", "Again: "): expect(p); send("rootpass1")
expect("user name"); send("alice")
expect("full name"); send("Alice Example")
for p in ("New password", "Again: "): expect(p); send("alicepass1")
expect("You can log in now")
expect("login: "); send("root"); expect("Password: "); send("rootpass1"); expect(prompt)
print("ok: logged in as root")

if part == "wg":
    # WireGuard
    check(f"fetch -o /tmp/office.conf http://10.0.2.2:{FP}/office.conf")
    check("vpn import /tmp/office.conf", "office kept (WireGuard)")
    check("vpn list", "office\tWireGuard")
    check("vpn up office", "office connected, address 10.9.0.2", timeout=40)
    check("vpn", "office (WireGuard): connected", "address 10.9.0.2/24", "DNS 10.9.0.1", "routes: 10.9.0.0/24")
    check("fetch http://10.9.0.1:8080/whoami", "you are 10.9.0.2")
    check("fetch http://web.vpn.test:8080/whoami", "you are 10.9.0.2")
    print("ok: WireGuard: through the tunnel, a name from its DNS")
    t = time.time()
    check("fetch -o /tmp/big http://10.9.0.1:8080/big", timeout=120)
    check("ls -l /tmp/big", str(len(big)))
    print(f"ok: WireGuard: {len(big)} bytes down in {time.time() - t:.1f} s")
    show = sh("wg", "show", "wg0", "dump")
    if "10.9.0.2/32" not in show or show.split("\n")[1].split("\t")[4] == "0":
        sys.exit(f"FAIL: the kernel saw no handshake\n{show}")
    print("ok: the kernel's WireGuard saw the handshake and the data")
    time.sleep(5 * SLOW)                                       # idle, then still there
    check("fetch http://10.9.0.1:8080/whoami", "you are 10.9.0.2")
    check("vpn down", "office disconnected")
    check("fetch http://10.9.0.1:8080/whoami", "you are", absent=("10.9.0.2",))
    check("vpn", "not connected")
    print("ok: WireGuard: down, the same address reached the ordinary way")
    check(f"fetch -o /tmp/wrong.conf http://10.0.2.2:{FP}/wrong.conf")
    check("vpn import /tmp/wrong.conf", "wrong kept (WireGuard)")
    check("vpn up wrong", "no answer from the server", timeout=45)
    check("vpn down", "wrong disconnected")
    print("ok: WireGuard: the wrong server key: no answer, said so")
elif not have_ovpn:
    print("SKIP: OpenVPN (no openvpn: apt-get download openvpn libpkcs11-helper1t64, then dpkg -x each into build/host/vpn)")
elif part == "udp":
    check("mkdir /tmp/ovpn")
    for f in ("udp.ovpn", "ca.crt", "ec.crt", "ec.key", "ta.key"): check(f"fetch -o /tmp/ovpn/{f} http://10.0.2.2:{FP}/{f}")
    check("vpn import /tmp/ovpn/udp.ovpn", "udp kept (OpenVPN)")
    check("vpn up udp", "udp connected, address 10.8.0.2", timeout=40)
    check("vpn", "udp (OpenVPN): connected", "address 10.8.0.2/24", "DNS 10.8.0.1")
    check("fetch http://10.8.0.1:8080/whoami", "you are 10.8.0.2")
    check("fetch http://web.vpn.test:8080/whoami", "you are 10.8.0.2")
    t = time.time()
    check("fetch -o /tmp/big2 http://10.8.0.1:8080/big", timeout=120)
    check("ls -l /tmp/big2", str(len(big)))
    print(f"ok: OpenVPN (UDP, tls-crypt, an EC certificate, TLS 1.3): {len(big)} bytes down in {time.time() - t:.1f} s")
    time.sleep(5 * SLOW)
    check("fetch http://10.8.0.1:8080/whoami", "you are 10.8.0.2")
    check("vpn down", "udp disconnected")
    for i in range(3):                                         # at once again: the old one must not end the new one
        check("vpn up udp", "udp connected")
        if i < 2: check("vpn down", "udp disconnected")
    time.sleep(5 * SLOW)
    check("fetch http://10.8.0.1:8080/whoami", "you are 10.8.0.2")
    check("vpn down", "udp disconnected")
    print("ok: OpenVPN: down and up again at once, three times: the last one stays")
    for f in ("rsa.ovpn", "wrongname.ovpn"): check(f"fetch -o /tmp/{f} http://10.0.2.2:{FP}/{f}")
    check("vpn import /tmp/rsa.ovpn", "rsa kept (OpenVPN)")
    check("vpn up rsa", "rsa connected", timeout=40)
    check("fetch http://10.8.0.1:8080/whoami", "you are 10.8.0.", absent=("10.8.0.1\r", "10.8.0.1\n"))   # (.1: not through the tunnel)
    check("vpn down", "rsa disconnected")
    print("ok: OpenVPN: an RSA client certificate (RSA-PSS in TLS 1.3)")
    check("vpn import /tmp/wrongname.ovpn", "wrongname kept")
    check("vpn up wrongname", "bears another name", timeout=40)
    check("vpn down")
    print("ok: OpenVPN: a server with another name refused (verify-x509-name)")
else:
    check(f"fetch -o /tmp/tcp.ovpn http://10.0.2.2:{FP}/tcp.ovpn")
    check("vpn import /tmp/tcp.ovpn", "tcp kept (OpenVPN); it needs a user and password")
    check("vpn up tcp", "a user and password are needed")
    check("vpn login tcp bob wrong")
    check("vpn up tcp", "refused the user name or password", timeout=60)
    print("ok: OpenVPN: a wrong password refused (AUTH_FAILED)")
    send("vpn login tcp bob"); expect("password for bob: "); send("tunnel pass"); expect(prompt)
    check("vpn up tcp", "tcp connected, address 10.8.1.", timeout=60)
    check("vpn", "tcp (OpenVPN): connected", "all traffic")
    check("fetch http://10.8.1.1:8080/whoami", "you are 10.8.1.6")
    check("fetch http://10.9.0.1:8080/whoami", "you are 10.8.1.6")
    print("ok: OpenVPN (TCP, tls-auth, TLS 1.2, a password): all traffic through it")
    time.sleep(30 * SLOW)                                      # the server's new keys: every 20 s
    check("fetch http://10.8.1.1:8080/whoami", "you are 10.8.1.6")
    t = time.time()
    check("fetch -o /tmp/big3 http://10.8.1.1:8080/big", timeout=120)
    check("ls -l /tmp/big3", str(len(big)))
    log_ = open(f"{top}/tcp.log").read()
    if "soft reset" not in log_ or "out of sync" in log_ or log_.count("PUSH_REPLY") != 1:
        sys.exit("FAIL: no new keys in the server's log, or a new connection\n" + log_[-3000:])
    print(f"ok: OpenVPN (TCP): new keys (soft reset), then {len(big)} bytes in {time.time() - t:.1f} s")
    check("vpn down", "tcp disconnected")

send("sync"); expect(prompt)
qemu.kill()
print("PASS")
