#!/usr/bin/env python3
"""A small SMB2 file server for the tests (tools/filestest.py): the
dialects 2.0.2 and 2.1, over folders on the host, with one account.

  The login: SPNEGO and NTLMv2, checked as Windows does (the NT proof, the
  NTLM MIC over the three messages, SPNEGO's mechListMIC); then every
  request must be signed (HMAC-SHA-256 with the session key), and every
  answer is. Anonymous logins only when anon=True (share list only).
  Commands: NEGOTIATE (and an SMB1 one that offers SMB2), SESSION_SETUP,
  LOGOFF, TREE_CONNECT / DISCONNECT, CREATE, CLOSE, FLUSH, READ, WRITE,
  QUERY_DIRECTORY, QUERY_INFO, SET_INFO (rename, delete, size, times),
  IOCTL (pipe transceive), ECHO; compounded requests too.
  IPC$ with the pipe srvsvc: DCE/RPC bind and NetrShareEnum (level 1).

start(shares, user, password, domain="TEST", anon=False) -> a server with
.port, .log (the commands seen) and .bad (what it refused, and why);
shares: {name: host folder}. `python3 smbserver.py PORT USER PASSWORD
NAME=FOLDER...` runs one, to try it with smbclient.

Part of SIEOS. (c) Olivier Moulin. SPDX-License-Identifier: GPL-3.0-only
"""
import fnmatch, hashlib, hmac, os, socket, struct, sys, threading, time, uuid

# ---- MD4 (RFC 1320): Python's hashlib may not have it.
def md4(data):
    def f(x, y, z): return (x & y) | (~x & z)
    def g(x, y, z): return (x & y) | (x & z) | (y & z)
    def h(x, y, z): return x ^ y ^ z
    def rol(v, s): v &= 0xffffffff; return ((v << s) | (v >> (32 - s))) & 0xffffffff
    m = bytearray(data) + b"\x80"
    while len(m) % 64 != 56:
        m.append(0)
    m += struct.pack("<Q", len(data) * 8)
    a, b, c, d = 0x67452301, 0xefcdab89, 0x98badcfe, 0x10325476
    for i in range(0, len(m), 64):
        x = struct.unpack("<16I", m[i:i + 64])
        aa, bb, cc, dd = a, b, c, d
        for k in range(16):
            s = (3, 7, 11, 19)[k % 4]
            if k % 4 == 0: a = rol(a + f(b, c, d) + x[k], s)
            elif k % 4 == 1: d = rol(d + f(a, b, c) + x[k], s)
            elif k % 4 == 2: c = rol(c + f(d, a, b) + x[k], s)
            else: b = rol(b + f(c, d, a) + x[k], s)
        for k in range(16):
            j = (0, 4, 8, 12, 1, 5, 9, 13, 2, 6, 10, 14, 3, 7, 11, 15)[k]
            s = (3, 5, 9, 13)[k % 4]
            if k % 4 == 0: a = rol(a + g(b, c, d) + x[j] + 0x5a827999, s)
            elif k % 4 == 1: d = rol(d + g(a, b, c) + x[j] + 0x5a827999, s)
            elif k % 4 == 2: c = rol(c + g(d, a, b) + x[j] + 0x5a827999, s)
            else: b = rol(b + g(c, d, a) + x[j] + 0x5a827999, s)
        for k in range(16):
            j = (0, 8, 4, 12, 2, 10, 6, 14, 1, 9, 5, 13, 3, 11, 7, 15)[k]
            s = (3, 9, 11, 15)[k % 4]
            if k % 4 == 0: a = rol(a + h(b, c, d) + x[j] + 0x6ed9eba1, s)
            elif k % 4 == 1: d = rol(d + h(a, b, c) + x[j] + 0x6ed9eba1, s)
            elif k % 4 == 2: c = rol(c + h(d, a, b) + x[j] + 0x6ed9eba1, s)
            else: b = rol(b + h(c, d, a) + x[j] + 0x6ed9eba1, s)
        a, b, c, d = (a + aa) & 0xffffffff, (b + bb) & 0xffffffff, (c + cc) & 0xffffffff, (d + dd) & 0xffffffff
    return struct.pack("<4I", a, b, c, d)


def rc4(key, data):
    s, j, out = list(range(256)), 0, bytearray()
    for i in range(256):
        j = (j + s[i] + key[i % len(key)]) & 255
        s[i], s[j] = s[j], s[i]
    i = j = 0
    for ch in data:
        i = (i + 1) & 255
        j = (j + s[i]) & 255
        s[i], s[j] = s[j], s[i]
        out.append(ch ^ s[(s[i] + s[j]) & 255])
    return bytes(out)


def hmd5(k, m): return hmac.new(k, m, hashlib.md5).digest()


# ---- DER, just what SPNEGO needs.
def der(tag, content):
    n = len(content)
    if n < 128: l = bytes([n])
    elif n < 256: l = bytes([0x81, n])
    else: l = bytes([0x82, n >> 8, n & 255])
    return bytes([tag]) + l + content


def der_items(b):
    """The elements of b: [(tag, content, whole)]."""
    out, i = [], 0
    while i + 2 <= len(b):
        tag, l, h = b[i], b[i + 1], 2
        if l & 0x80:
            k = l & 0x7f
            l, h = int.from_bytes(b[i + 2:i + 2 + k], "big"), 2 + k
        out.append((tag, b[i + h:i + h + l], b[i:i + h + l]))
        i += h + l
    return out


NTLM_OID = bytes.fromhex("060a2b0601040182370202 0a".replace(" ", ""))
SPNEGO_OID = bytes.fromhex("06062b0601050502")

FT = 116444736000000000
def ft(t): return int(t * 10000000) + FT

S = dict(OK=0, MORE=0xC0000016, LOGON=0xC000006D, DENIED=0xC0000022, NOFILE=0xC0000034, NOPATH=0xC000003A,
         EXISTS=0xC0000035, NOTEMPTY=0xC0000101, ISDIR=0xC00000BA, NOTDIR=0xC0000103, NOMORE=0x80000006,
         NOSUCH=0xC000000F, EOF=0xC0000011, BADNAME=0xC00000CC, NOTSUP=0xC00000BB, INVAL=0xC000000D,
         CLOSED=0xC0000128, INFOCLASS=0xC0000003, NETNAME=0xC00000CC, USERSESSION=0xC0000203)


class Open:
    def __init__(self, path, rel, isdir, pipe=None):
        self.path, self.rel, self.isdir, self.pipe = path, rel, isdir, pipe
        self.delete, self.listing, self.out = False, None, b""


class Conn(threading.Thread):
    def __init__(self, srv, sock):
        super().__init__(daemon=True)
        self.srv, self.s = srv, sock
        self.dialect, self.key, self.signing, self.sid, self.user = 0, None, False, 0, None
        self.trees, self.opens, self.next_id, self.ntlm = {}, {}, 1, None

    def bad(self, why):
        self.srv.bad.append(why)

    def recv(self, n):
        b = b""
        while len(b) < n:
            d = self.s.recv(n - len(b))
            if not d:
                raise EOFError
            b += d
        return b

    def run(self):
        try:
            while True:
                h = self.recv(4)
                n = int.from_bytes(h[1:], "big")
                self.packet(self.recv(n))
        except (EOFError, OSError):
            pass
        finally:
            self.s.close()

    # ---- framing, compounding, signing
    def packet(self, p):
        if p[:4] == b"\xffSMB":                 # SMB1 negotiate: answer with SMB2 (dialect 2.??)
            self.srv.log.append("SMB1-NEGOTIATE")
            self.send([self.negotiate_rsp(0x2ff, {"mid": 0, "cmd": 0, "credits": 1, "flags": 0, "tid": 0, "sid": 0, "signed": False}, 0)])
            return
        out, i, last_fid = [], 0, None
        tid = sid = 0
        while True:
            nxt = struct.unpack_from("<I", p, i + 20)[0]
            m = p[i:i + nxt] if nxt else p[i:]
            if m[:4] != b"\xfeSMB":
                self.bad("not SMB2")
                return
            cmd, credits = struct.unpack_from("<HH", m, 12)
            flags, mid = struct.unpack_from("<I", m, 16)[0], struct.unpack_from("<Q", m, 24)[0]
            related = flags & 4 and i > 0
            if not related:
                tid, sid = struct.unpack_from("<I", m, 36)[0], struct.unpack_from("<Q", m, 40)[0]
            signed = bool(flags & 8)
            hd = {"mid": mid, "cmd": cmd, "credits": max(credits, 1), "flags": flags, "tid": tid, "sid": sid,
                  "signed": signed, "related": related}
            if self.signing and cmd not in (0, 1, 13) and not signed:
                self.bad("an unsigned request (%d) after the login" % cmd)
                out.append(self.error(hd, S["DENIED"]))
            elif signed and self.key and cmd != 1 and not self.check_sig(m):
                self.bad("a request (%d) with a wrong signature" % cmd)
                out.append(self.error(hd, S["DENIED"]))
            else:
                if related and last_fid is not None:
                    hd["last_fid"] = last_fid
                try:
                    r = self.dispatch(hd, m[64:], m)
                except (OSError, struct.error, IndexError, ValueError) as e:
                    self.bad("%s: %r" % (cmd, e))
                    r = self.error(hd, S["INVAL"])
                out.append(r)
                if hd.get("fid") is not None:
                    last_fid = hd["fid"]
            if not nxt:
                break
            i += nxt
        self.send(out)

    def check_sig(self, m):
        got = m[48:64]
        z = m[:48] + b"\0" * 16 + m[64:]
        return hmac.compare_digest(hmac.new(self.key, z, hashlib.sha256).digest()[:16], got)

    def hdr(self, hd, status, body):
        flags = 1 | (hd["flags"] & 4)          # a response (related if the request was)
        h = struct.pack("<4sHHIHHII", b"\xfeSMB", 64, 0, status, hd["cmd"], hd["credits"], flags, 0)
        h += struct.pack("<QIIQ", hd["mid"], 0, hd.get("rtid", hd["tid"]), hd.get("rsid", hd["sid"])) + b"\0" * 16
        return [h, body, hd]

    def error(self, hd, status):
        return self.hdr(hd, status, struct.pack("<HBBI", 9, 0, 0, 0) + b"\0")

    def send(self, msgs):
        out = b""
        for k, (h, body, hd) in enumerate(msgs):
            m = bytearray(h + body)
            if k < len(msgs) - 1:
                while len(m) % 8:
                    m.append(0)
                struct.pack_into("<I", m, 20, len(m))
            sign = self.key and (hd["signed"] or hd.get("sign_anyway")) and hd["cmd"] != 0
            if sign:
                struct.pack_into("<I", m, 16, struct.unpack_from("<I", m, 16)[0] | 8)
                m[48:64] = hmac.new(self.key, bytes(m), hashlib.sha256).digest()[:16]
            out += m
        self.s.sendall(len(out).to_bytes(4, "big") + out)

    # ---- the commands
    def dispatch(self, hd, b, m):
        cmd = hd["cmd"]
        name = ["NEGOTIATE", "SESSION_SETUP", "LOGOFF", "TREE_CONNECT", "TREE_DISCONNECT", "CREATE", "CLOSE", "FLUSH",
                "READ", "WRITE", "LOCK", "IOCTL", "CANCEL", "ECHO", "QUERY_DIRECTORY", "CHANGE_NOTIFY", "QUERY_INFO",
                "SET_INFO", "OPLOCK_BREAK"][cmd] if cmd < 19 else str(cmd)
        self.srv.log.append(name)
        if cmd == 0:
            n = struct.unpack_from("<H", b, 2)[0]
            ds = struct.unpack_from("<%dH" % n, b, 36)
            d = 0x210 if 0x210 in ds else 0x202 if 0x202 in ds else 0
            if not d:
                return self.error(hd, S["NOTSUP"])
            self.dialect = d
            return self.negotiate_rsp(d, hd, 0)
        if cmd == 1:
            return self.session_setup(hd, b, m)
        if cmd == 13:
            return self.hdr(hd, 0, struct.pack("<HH", 4, 0))
        if hd["sid"] != self.sid or not self.user:
            return self.error(hd, S["USERSESSION"])
        if cmd == 2:
            self.user, self.key, self.signing = None, None, False
            return self.hdr(hd, 0, struct.pack("<HH", 4, 0))
        if cmd == 3:
            po, pl = struct.unpack_from("<HH", b, 4)
            path = m[po:po + pl].decode("utf-16-le")
            share = path.rsplit("\\", 1)[-1]
            if share.upper() == "IPC$":
                root, kind = None, 2
            elif share.lower() in self.srv.shares and self.user != "":
                root, kind = self.srv.shares[share.lower()], 1
            else:
                return self.error(hd, S["NETNAME"])
            tid = self.next_id
            self.next_id += 1
            self.trees[tid] = (share, root)
            hd["rtid"] = tid
            return self.hdr(hd, 0, struct.pack("<HBBIII", 16, kind, 0, 0, 0, 0x001f01ff))
        if hd["tid"] not in self.trees:
            return self.error(hd, 0xC00000C9)       # STATUS_NETWORK_NAME_DELETED
        share, root = self.trees[hd["tid"]]
        if cmd == 4:
            del self.trees[hd["tid"]]
            return self.hdr(hd, 0, struct.pack("<HH", 4, 0))
        if cmd == 5:
            return self.create(hd, b, m, root)
        fid = b[8:24] if cmd in (6, 7, 14) else b[16:32] if cmd in (8, 9, 17) else b[24:40] if cmd == 16 else b[8:24] if cmd == 11 else None
        if fid == b"\xff" * 16 and "last_fid" in hd:
            fid = hd["last_fid"]
        o = self.opens.get(fid)
        hd["fid"] = fid
        if cmd == 11 and struct.unpack_from("<I", b, 4)[0] != 0x0011C017:
            return self.error(hd, 0xC0000010)      # STATUS_INVALID_DEVICE_REQUEST (no DFS, no other FSCTL)
        if o is None:
            return self.error(hd, S["CLOSED"])
        if cmd == 6:
            return self.close(hd, b, fid, o)
        if cmd == 7:
            return self.hdr(hd, 0, struct.pack("<HH", 4, 0))
        if cmd == 8:
            return self.read(hd, b, o)
        if cmd == 9:
            return self.write(hd, b, m, o)
        if cmd == 11:
            io, il = struct.unpack_from("<II", b, 24)
            o.out = self.rpc(m[io:io + il])
            out, o.out = o.out, b""
            body = struct.pack("<HHI16sIIIIII", 49, 0, 0x0011C017, fid, 112, 0, 112, len(out), 0, 0) + out
            return self.hdr(hd, 0, body)
        if cmd == 14:
            return self.query_dir(hd, b, m, o)
        if cmd == 16:
            return self.query_info(hd, b, o)
        if cmd == 17:
            return self.set_info(hd, b, m, o, root)
        return self.error(hd, S["NOTSUP"])

    def negotiate_rsp(self, d, hd, _):
        blob = der(0x60, SPNEGO_OID + der(0xa0, der(0x30, der(0xa0, der(0x30, NTLM_OID)))))
        now = ft(time.time())
        body = struct.pack("<HHHH16sIIIIQQHHI", 65, 3, d, 0, self.srv.guid, 0, 65536, 65536, 65536, now, 0, 128,
                           len(blob), 0) + blob
        return self.hdr(hd, 0, body)

    # ---- the login: SPNEGO around NTLMSSP
    def session_setup(self, hd, b, m):
        so, sl = struct.unpack_from("<HH", b, 12)
        blob = m[so:so + sl]
        tok, mic, mechs = blob, None, None
        if blob[:1] == b"\x60":
            items = der_items(der_items(blob)[0][1])
            for tag, c, w in der_items(der_items(items[1][1])[0][1]):
                if tag == 0xa0:
                    mechs = c
                elif tag == 0xa2:
                    tok = der_items(c)[0][1]
            self.spnego = True
        elif blob[:1] == b"\xa1":
            for tag, c, w in der_items(der_items(der_items(blob)[0][1])[0][1]):
                if tag == 0xa2:
                    tok = der_items(c)[0][1]
                elif tag == 0xa3:
                    mic = der_items(c)[0][1]
        if tok[:8] != b"NTLMSSP\0":
            self.bad("not NTLM")
            return self.error(hd, S["LOGON"])
        kind = struct.unpack_from("<I", tok, 8)[0]
        if kind == 1:
            return self.challenge(hd, tok, mechs)
        if kind == 3 and self.ntlm:
            return self.authenticate(hd, tok, mic)
        return self.error(hd, S["LOGON"])

    def ss_rsp(self, hd, status, token, flags=0):
        return self.hdr(hd, status, struct.pack("<HHHH", 9, flags, 72, len(token)) + token)

    def challenge(self, hd, neg, mechs):
        cf = struct.unpack_from("<I", neg, 12)[0]
        want = 0x1 | 0x4 | 0x10 | 0x200 | 0x800 | 0x8000 | 0x80000 | 0x2000000 | 0x20000000 | 0x40000000 | 0x80000000
        flags = (cf & want) | 0x10000 | 0x800000
        sc = os.urandom(8)
        dom = self.srv.domain.encode("utf-16-le")
        def av(i, v): return struct.pack("<HH", i, len(v)) + v
        ti = av(2, dom) + av(1, "SMBTEST".encode("utf-16-le")) + av(4, "test.local".encode("utf-16-le")) + \
            av(3, "smbtest.test.local".encode("utf-16-le")) + av(7, struct.pack("<Q", ft(time.time()))) + av(0, b"")
        chal = b"NTLMSSP\0" + struct.pack("<IHHII8s8sHHI8s", 2, len(dom), len(dom), 56, flags, sc, b"\0" * 8,
                                          len(ti), len(ti), 56 + len(dom), b"\x0a\x00\x61\x4a\x00\x00\x00\x0f") + dom + ti
        self.ntlm = {"neg": neg, "chal": chal, "sc": sc, "mechs": mechs}
        self.sid = int.from_bytes(os.urandom(8), "little") | 1
        hd["rsid"] = self.sid
        tok = chal
        if getattr(self, "spnego", False):
            tok = der(0xa1, der(0x30, der(0xa0, der(0x0a, b"\x01")) + der(0xa1, NTLM_OID) + der(0xa2, der(0x04, chal))))
        return self.ss_rsp(hd, S["MORE"], tok)

    @staticmethod
    def ntlm_sig(key, way, msg):
        sk = hashlib.md5(key + b"session key to %s signing key magic constant\0" % way).digest()
        ek = hashlib.md5(key + b"session key to %s sealing key magic constant\0" % way).digest()
        return b"\x01\0\0\0" + rc4(ek, hmd5(sk, b"\0\0\0\0" + msg)[:8]) + b"\0\0\0\0"

    def authenticate(self, hd, a, mic):
        def field(at):
            n, off = struct.unpack_from("<H", a, at)[0], struct.unpack_from("<I", a, at + 4)[0]
            return a[off:off + n]
        nt, dom, user, enc = field(20), field(28).decode("utf-16-le"), field(36).decode("utf-16-le"), field(52)
        flags = struct.unpack_from("<I", a, 60)[0]
        st = self.ntlm
        self.ntlm = None
        if not nt and not user:
            if not self.srv.anon:
                self.bad("an anonymous login")
                return self.error(hd, S["LOGON"])
            self.user, self.key = "", None
            hd["rsid"] = self.sid
            tok = der(0xa1, der(0x30, der(0xa0, der(0x0a, b"\x00"))))
            return self.ss_rsp(hd, 0, tok, 2)
        if user.upper() != self.srv.user.upper() or len(nt) < 48:
            self.bad("user %r" % user)
            return self.error(hd, S["LOGON"])
        ntowf = hmd5(md4(self.srv.password.encode("utf-16-le")), (user.upper() + dom).encode("utf-16-le"))
        proof, blob = nt[:16], nt[16:]
        if not hmac.compare_digest(hmd5(ntowf, st["sc"] + blob), proof):
            self.bad("a wrong NT proof (password) for %r in %r" % (user, dom))
            return self.error(hd, S["LOGON"])
        base = hmd5(ntowf, proof)
        key = rc4(base, enc) if flags & 0x40000000 and len(enc) == 16 else base
        has_mic, i = False, 28
        while i + 4 <= len(blob):
            t, n = struct.unpack_from("<HH", blob, i)
            if t == 0:
                break
            if t == 6 and struct.unpack_from("<I", blob, i + 4)[0] & 2:
                has_mic = True
            i += 4 + n
        if has_mic:
            z = a[:72] + b"\0" * 16 + a[88:]
            if not hmac.compare_digest(hmd5(key, st["neg"] + st["chal"] + z), a[72:88]):
                self.bad("a wrong NTLM MIC")
                return self.error(hd, S["LOGON"])
        tok = b""
        if getattr(self, "spnego", False):
            extra = b""
            if has_mic and st["mechs"] is not None:
                if mic is None:
                    self.bad("no SPNEGO mechListMIC")
                    return self.error(hd, S["LOGON"])
                if mic != self.ntlm_sig(key, b"client-to-server", st["mechs"]):
                    self.bad("a wrong SPNEGO mechListMIC")
                    return self.error(hd, S["LOGON"])
                extra = der(0xa3, der(0x04, self.ntlm_sig(key, b"server-to-client", st["mechs"])))
            tok = der(0xa1, der(0x30, der(0xa0, der(0x0a, b"\x00")) + extra))
        self.user, self.key, self.signing = user, key, True
        hd["rsid"] = self.sid
        hd["sign_anyway"] = True
        return self.ss_rsp(hd, 0, tok)

    # ---- files
    def where(self, root, rel):
        p = os.path.normpath(os.path.join(root, rel))
        if p != root and not p.startswith(root + os.sep):
            raise ValueError("outside the share")
        return p

    @staticmethod
    def info(path):
        st = os.stat(path)
        d = os.path.isdir(path)
        eof = 0 if d else st.st_size
        return dict(c=ft(st.st_ctime), a=ft(st.st_atime), m=ft(st.st_mtime), ch=ft(st.st_ctime), eof=eof,
                    alloc=(eof + 4095) // 4096 * 4096, attrs=0x10 if d else 0x80, dir=d, ino=st.st_ino)

    def create(self, hd, b, m, root):
        access, attrs, share, disp, opts = struct.unpack_from("<IIIII", b, 24)
        no, nl = struct.unpack_from("<HH", b, 44)
        name = m[no:no + nl].decode("utf-16-le") if nl else ""
        rel = name.replace("\\", "/").strip("/")
        fid = os.urandom(16)
        hd["fid"] = fid
        if root is None:
            if rel.lower() != "srvsvc":
                return self.error(hd, S["NOFILE"])
            self.opens[fid] = Open(None, rel, False, pipe=True)
            body = struct.pack("<HBBIQQQQQQII16sII", 89, 0, 0, 1, 0, 0, 0, 0, 4096, 0, 0x80, 0, fid, 0, 0) + b"\0"
            return self.hdr(hd, 0, body)
        try:
            path = self.where(root, rel)
        except ValueError:
            return self.error(hd, S["DENIED"])
        exists = os.path.exists(path)
        isdir = exists and os.path.isdir(path)
        if not exists and not os.path.isdir(os.path.dirname(path)):
            return self.error(hd, S["NOPATH"])
        if exists and opts & 1 and not isdir:
            return self.error(hd, S["NOTDIR"])
        if exists and opts & 0x40 and isdir:
            return self.error(hd, S["ISDIR"])
        if disp in (1, 4) and not exists:
            return self.error(hd, S["NOFILE"])
        if disp == 2 and exists:
            return self.error(hd, S["EXISTS"])
        action = 1
        if not exists:
            if opts & 1:
                os.mkdir(path)
                isdir = True
            else:
                open(path, "wb").close()
            action = 2
        elif disp in (0, 4, 5) and not isdir:
            open(path, "wb").close()
            action = 3
        o = Open(path, rel, isdir)
        o.delete = bool(opts & 0x1000)
        if o.delete and isdir and os.listdir(path):
            return self.error(hd, S["NOTEMPTY"])
        self.opens[fid] = o
        i = self.info(path)
        body = struct.pack("<HBBIQQQQQQII16sII", 89, 0, 0, action, i["c"], i["a"], i["m"], i["ch"], i["alloc"],
                           i["eof"], i["attrs"], 0, fid, 0, 0) + b"\0"
        return self.hdr(hd, 0, body)

    def close(self, hd, b, fid, o):
        flags = struct.unpack_from("<H", b, 2)[0]
        del self.opens[fid]
        body = struct.pack("<HHI", 60, flags, 0) + b"\0" * 52
        if o.path:
            if flags & 1:
                i = self.info(o.path)
                body = struct.pack("<HHIQQQQQQI", 60, flags, 0, i["c"], i["a"], i["m"], i["ch"], i["alloc"], i["eof"], i["attrs"])
            if o.delete:
                try:
                    os.rmdir(o.path) if o.isdir else os.unlink(o.path)
                except OSError as e:
                    self.bad("delete %s: %s" % (o.rel, e))
        return self.hdr(hd, 0, body)

    def read(self, hd, b, o):
        n, off = struct.unpack_from("<IQ", b, 4)
        if o.pipe:
            d, o.out = o.out[:n], o.out[n:]
            if not d:
                return self.error(hd, 0xC00000D9)         # STATUS_PIPE_EMPTY
            st = 0x80000005 if o.out else 0
            return self.hdr(hd, st, struct.pack("<HBBIII", 17, 80, 0, len(d), len(o.out), 0) + d)
        if o.isdir:
            return self.error(hd, S["ISDIR"])
        with open(o.path, "rb") as f:
            f.seek(off)
            d = f.read(min(n, 65536))
        if not d:
            return self.error(hd, S["EOF"])
        return self.hdr(hd, 0, struct.pack("<HBBIII", 17, 80, 0, len(d), 0, 0) + d)

    def write(self, hd, b, m, o):
        do, n, off = struct.unpack_from("<HIQ", b, 2)
        d = m[do:do + n]
        if o.pipe:
            o.out = self.rpc(d)
        elif o.isdir:
            return self.error(hd, S["ISDIR"])
        else:
            with open(o.path, "r+b") as f:
                f.seek(off)
                f.write(d)
        return self.hdr(hd, 0, struct.pack("<HHIIHH", 17, 0, len(d), 0, 0, 0) + b"\0")

    def entry(self, cls, name, path):
        i = self.info(path)
        n = name.encode("utf-16-le")
        if cls == 12:
            return struct.pack("<III", 0, 0, len(n)) + n
        e = struct.pack("<IIQQQQQQII", 0, 0, i["c"], i["a"], i["m"], i["ch"], i["eof"], i["alloc"], i["attrs"], len(n))
        if cls == 1: return e + n
        if cls == 2: return e + struct.pack("<I", 0) + n
        if cls == 3: return e + struct.pack("<IBB24s", 0, 0, 0, b"") + n
        if cls == 37: return e + struct.pack("<IBB24sHQ", 0, 0, 0, b"", 0, i["ino"]) + n
        if cls == 38: return e + struct.pack("<IIQ", 0, 0, i["ino"]) + n
        return None

    def query_dir(self, hd, b, m, o):
        cls, flags = b[2], b[3]
        no, nl, outlen = struct.unpack_from("<HHI", b, 24)
        pat = m[no:no + nl].decode("utf-16-le") if nl else "*"
        if not o.isdir or o.pipe:
            return self.error(hd, S["INVAL"])
        if flags & 0x11 or o.listing is None:
            names = [".", ".."] + sorted(os.listdir(o.path))
            o.listing = [x for x in names if pat == "*" or fnmatch.fnmatch(x.lower(), pat.lower())]
            if not o.listing:
                o.listing = []
                return self.error(hd, S["NOSUCH"])
        if not o.listing:
            return self.error(hd, S["NOMORE"])
        buf, last = b"", None
        while o.listing:
            name = o.listing[0]
            p = o.path if name == "." else os.path.dirname(o.path) if name == ".." else os.path.join(o.path, name)
            e = self.entry(cls, name, p)
            if e is None:
                return self.error(hd, S["INFOCLASS"])
            pad = (-len(buf)) % 8
            if len(buf) + pad + len(e) > outlen:
                break
            if last is not None:
                buf += b"\0" * pad
                buf = buf[:last] + struct.pack("<I", len(buf) - last) + buf[last + 4:]
            last = len(buf)
            buf += e
            o.listing.pop(0)
            if flags & 2:
                break
        if not buf:
            return self.error(hd, 0xC0000023)               # STATUS_BUFFER_TOO_SMALL
        return self.hdr(hd, 0, struct.pack("<HHI", 9, 72, len(buf)) + buf)

    def query_info(self, hd, b, o):
        itype, cls = b[2], b[3]
        outlen = struct.unpack_from("<I", b, 4)[0]
        if o.pipe:
            d = struct.pack("<QQIBBH", 4096, 0, 1, 0, 0, 0) if (itype, cls) == (1, 5) else None
        elif itype == 1:
            i = self.info(o.path)
            basic = struct.pack("<QQQQII", i["c"], i["a"], i["m"], i["ch"], i["attrs"], 0)
            std = struct.pack("<QQIBBH", i["alloc"], i["eof"], 1, int(o.delete), int(i["dir"]), 0)
            nm = ("\\" + o.rel.replace("/", "\\")).encode("utf-16-le")
            d = {4: basic, 5: std, 6: struct.pack("<Q", i["ino"]), 7: b"\0" * 4, 8: struct.pack("<I", 0x001f01ff),
                 14: b"\0" * 8, 16: b"\0" * 4, 17: b"\0" * 4,
                 18: basic + std + struct.pack("<QIIQII", i["ino"], 0, 0x001f01ff, 0, 0, 0) + struct.pack("<I", len(nm)) + nm,
                 22: b"" if i["dir"] else struct.pack("<IIQQ", 0, 14, i["eof"], i["alloc"]) + "::$DATA".encode("utf-16-le"),
                 34: struct.pack("<QQQQQQII", i["c"], i["a"], i["m"], i["ch"], i["alloc"], i["eof"], i["attrs"], 0),
                 35: struct.pack("<II", i["attrs"], 0)}.get(cls)
        elif itype == 2:
            import shutil
            u = shutil.disk_usage(o.path)
            lab = "TEST".encode("utf-16-le")
            fsn = "NTFS".encode("utf-16-le")
            d = {1: struct.pack("<QIIBB", 0, 0x1234, len(lab), 0, 0) + lab,
                 3: struct.pack("<QQII", u.total // 4096, u.free // 4096, 8, 512),
                 4: struct.pack("<II", 7, 0),
                 5: struct.pack("<III", 7, 255, len(fsn)) + fsn,
                 7: struct.pack("<QQQII", u.total // 4096, u.free // 4096, u.free // 4096, 8, 512),
                 11: struct.pack("<7I", 512, 512, 512, 512, 0, 0, 0)}.get(cls)
        else:
            d = None
        if d is None:
            return self.error(hd, S["NOTSUP"] if itype == 3 else S["INFOCLASS"])
        st = 0
        if len(d) > outlen:
            d, st = d[:outlen], 0x80000005
        return self.hdr(hd, st, struct.pack("<HHI", 9, 72, len(d)) + d)

    def set_info(self, hd, b, m, o, root):
        itype, cls = b[2], b[3]
        n, off = struct.unpack_from("<IH", b, 4)
        d = m[off:off + n]
        if itype != 1 or o.pipe:
            return self.error(hd, S["NOTSUP"])
        if cls == 4:
            mt = struct.unpack_from("<Q", d, 16)[0]
            if mt and mt != 0xffffffffffffffff:
                t = (mt - FT) / 10000000
                os.utime(o.path, (t, t))
        elif cls == 10:
            replace, nl = d[0], struct.unpack_from("<I", d, 16)[0]
            new = d[20:20 + nl].decode("utf-16-le").replace("\\", "/").strip("/")
            try:
                np = self.where(root, new)
            except ValueError:
                return self.error(hd, S["DENIED"])
            if os.path.exists(np) and not replace:
                return self.error(hd, S["EXISTS"])
            if not os.path.isdir(os.path.dirname(np)):
                return self.error(hd, S["NOPATH"])
            os.replace(o.path, np)
            o.path, o.rel = np, new
        elif cls == 13:
            if d[0] and o.isdir and os.listdir(o.path):
                return self.error(hd, S["NOTEMPTY"])
            o.delete = bool(d[0])
        elif cls == 20:
            os.truncate(o.path, struct.unpack_from("<Q", d, 0)[0])
        elif cls != 19:
            return self.error(hd, S["NOTSUP"])
        return self.hdr(hd, 0, struct.pack("<H", 2))

    # ---- \PIPE\srvsvc: DCE/RPC, just enough for a share list
    SRVSVC = uuid.UUID("4b324fc8-1670-01d3-1278-5a47bf6ee188").bytes_le
    NDR = uuid.UUID("8a885d04-1ceb-11c9-9fe8-08002b104860").bytes_le

    def rpc(self, p):
        if len(p) < 16 or p[0] != 5:
            return b""
        ptype, call = p[2], struct.unpack_from("<I", p, 12)[0]
        def pdu(t, body):
            return struct.pack("<BBBB4sHHI", 5, 0, t, 3, b"\x10\0\0\0", 16 + len(body), 0, call) + body
        if ptype == 11:
            n, i, res = p[24], 28, b""
            for _ in range(n):
                nts = p[i + 2]
                abstract = p[i + 4:i + 24]
                ts = [p[i + 24 + 20 * k:i + 44 + 20 * k] for k in range(nts)]
                i += 24 + 20 * nts
                ok = abstract[:16] == self.SRVSVC and any(t[:16] == self.NDR for t in ts)
                res += struct.pack("<HH", 0, 0) + self.NDR + struct.pack("<I", 2) if ok else struct.pack("<HH", 2, 2) + b"\0" * 20
            addr = b"\\PIPE\\srvsvc\0"
            body = struct.pack("<HHIH", 4280, 4280, 0x12345, len(addr)) + addr
            while (16 + len(body)) % 4:
                body += b"\0"
            body += struct.pack("<BBH", n, 0, 0) + res
            return pdu(12, body)
        if ptype == 0:
            opnum = struct.unpack_from("<H", p, 22)[0]
            if opnum != 15:
                return pdu(3, struct.pack("<IHBBI", 0, 0, 0, 0, 0x1c010002) + b"\0" * 4)
            shares = sorted(self.srv.shares) + ["IPC$"]
            ptr = 0x20000
            def ndrs(s):
                u = (s + "\0").encode("utf-16-le")
                n = len(u) // 2
                return struct.pack("<III", n, 0, n) + u + b"\0" * ((-len(u)) % 4)
            st = struct.pack("<IIIII", 1, 1, ptr, len(shares), ptr) + struct.pack("<I", len(shares))
            for s in shares:
                st += struct.pack("<III", ptr, 0x80000003 if s == "IPC$" else 0, ptr)
            for s in shares:
                st += ndrs(s) + ndrs("IPC Service" if s == "IPC$" else "test share " + s)
            st += struct.pack("<IIII", len(shares), ptr, 0, 0)
            return pdu(2, struct.pack("<IHBB", len(st), 0, 0, 0) + st)
        return b""

class Server(threading.Thread):
    def __init__(self, shares, user, password, domain, anon, port):
        super().__init__(daemon=True)
        self.shares = {k.lower(): os.path.abspath(v) for k, v in shares.items()}
        self.user, self.password, self.domain, self.anon = user, password, domain, anon
        self.guid, self.log, self.bad = uuid.uuid4().bytes, [], []
        self.lst = socket.socket()
        self.lst.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        self.lst.bind(("0.0.0.0", port))
        self.lst.listen(8)
        self.port = self.lst.getsockname()[1]

    def run(self):
        while True:
            c, _ = self.lst.accept()
            Conn(self, c).start()


def start(shares, user, password, domain="TEST", anon=False, port=0):
    s = Server(shares, user, password, domain, anon, port)
    s.start()
    return s


if __name__ == "__main__":
    s = start(dict(a.split("=", 1) for a in sys.argv[4:]), sys.argv[2], sys.argv[3], port=int(sys.argv[1]))
    print("smb on port", s.port, flush=True)
    try:
        while True:
            time.sleep(1)
            while s.bad:
                print("refused:", s.bad.pop(0), flush=True)
    except KeyboardInterrupt:
        pass
