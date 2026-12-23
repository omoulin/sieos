#!/usr/bin/env python3
"""A small FTP server for the tests (tools/filestest.py): RFC 959 with
passive mode only, the subset SIEOS's files program uses, over a folder.

  USER PASS (one account; "anonymous" too when anon=True) TYPE SYST FEAT PWD CWD
  CDUP EPSV PASV MLSD (off when mlsd=False: LIST then) LIST NLST RETR STOR DELE
  MKD RMD RNFR RNTO SIZE MDTM NOOP ABOR QUIT

start(root, user, password, anon=False, mlsd=True, epsv=True) -> a server
with .port; `python3 ftpserver.py ROOT PORT USER PASSWORD` runs one (to try
it with curl).

Part of SIEOS. (c) Olivier Moulin. SPDX-License-Identifier: GPL-3.0-only
"""
import os, socket, sys, threading, time


class Session(threading.Thread):
    def __init__(self, srv, sock):
        super().__init__(daemon=True)
        self.srv, self.s, self.buf = srv, sock, b""
        self.cwd, self.user, self.ok, self.pasv, self.rnfr = "/", None, False, None, None

    def send(self, line):
        self.s.sendall(line.encode() + b"\r\n")

    def line(self):
        while b"\n" not in self.buf:
            d = self.s.recv(4096)
            if not d:
                return None
            self.buf += d
        l, self.buf = self.buf.split(b"\n", 1)
        return l.rstrip(b"\r").decode("utf-8", "replace")

    def real(self, p):
        """An FTP path (absolute or from cwd) -> the host's, inside root."""
        p = os.path.normpath(os.path.join(self.cwd, p or "."))
        p = "/" + p.lstrip("/")
        return os.path.join(self.srv.root, p.lstrip("/")), p

    def data(self):
        if not self.pasv:
            self.send("425 Use PASV or EPSV first")
            return None
        lst, self.pasv = self.pasv, None
        lst.settimeout(10)
        try:
            c, _ = lst.accept()
        except OSError:
            self.send("425 No data connection")
            return None
        finally:
            lst.close()
        return c

    def facts(self, path, name):
        st = os.stat(path)
        t = time.strftime("%Y%m%d%H%M%S", time.gmtime(st.st_mtime))
        kind = "dir" if os.path.isdir(path) else "file"
        return "type=%s;size=%d;modify=%s; %s" % (kind, st.st_size, t, name)

    def lsline(self, path, name):
        st = os.stat(path)
        d = os.path.isdir(path)
        t = time.strftime("%b %d %H:%M", time.gmtime(st.st_mtime)) if time.time() - st.st_mtime < 180 * 86400 \
            else time.strftime("%b %d  %Y", time.gmtime(st.st_mtime))
        return "%s 1 ftp ftp %12d %s %s" % ("drwxr-xr-x" if d else "-rw-r--r--", st.st_size, t, name)

    def run(self):
        try:
            self.serve()
        except (OSError, UnicodeError):
            pass
        finally:
            self.s.close()

    def serve(self):
        srv = self.srv
        self.send("220 test FTP server")
        while True:
            l = self.line()
            if l is None:
                return
            verb, _, arg = l.partition(" ")
            verb = verb.upper()
            srv.log.append(verb if verb != "PASS" else "PASS ***")
            if verb == "USER":
                self.user, self.ok = arg, False
                self.send("331 Password, please")
            elif verb == "PASS":
                if (self.user == srv.user and arg == srv.password) or (srv.anon and self.user == "anonymous"):
                    self.ok = True
                    self.send("230 Logged in")
                else:
                    self.send("530 Login incorrect")
            elif verb == "QUIT":
                self.send("221 Bye")
                return
            elif not self.ok:
                self.send("530 Please log in")
            elif verb in ("TYPE", "NOOP", "MODE", "STRU"):
                self.send("200 OK")
            elif verb == "SYST":
                self.send("215 UNIX Type: L8")
            elif verb == "FEAT":
                self.s.sendall(b"211-Features:\r\n" + (b" MLSD\r\n" if srv.mlsd else b"") + b" SIZE\r\n MDTM\r\n EPSV\r\n211 End\r\n")
            elif verb == "PWD":
                self.send('257 "%s"' % self.cwd)
            elif verb in ("CWD", "CDUP"):
                r, p = self.real(".." if verb == "CDUP" else arg)
                if os.path.isdir(r):
                    self.cwd = p
                    self.send("250 OK")
                else:
                    self.send("550 No such folder")
            elif verb in ("EPSV", "PASV"):
                if verb == "EPSV" and not srv.epsv:
                    self.send("500 Not understood")
                    continue
                if self.pasv:
                    self.pasv.close()
                self.pasv = socket.socket()
                self.pasv.bind(("0.0.0.0", 0))
                self.pasv.listen(1)
                port = self.pasv.getsockname()[1]
                if verb == "EPSV":
                    self.send("229 Entering Extended Passive Mode (|||%d|)" % port)
                else:
                    self.send("227 Entering Passive Mode (10,0,2,2,%d,%d)" % (port >> 8, port & 255))
            elif verb in ("MLSD", "LIST", "NLST"):
                if verb == "MLSD" and not srv.mlsd:
                    self.send("500 Not understood")
                    continue
                r, _ = self.real(arg if not arg.startswith("-") else "")
                if not os.path.isdir(r):
                    self.send("550 No such folder")
                    continue
                self.send("150 Here it comes")
                c = self.data()
                if not c:
                    continue
                out = []
                for n in sorted(os.listdir(r)):
                    p = os.path.join(r, n)
                    out.append(n if verb == "NLST" else self.facts(p, n) if verb == "MLSD" else self.lsline(p, n))
                c.sendall("".join(x + "\r\n" for x in out).encode())
                c.close()
                self.send("226 Done")
            elif verb == "RETR":
                r, _ = self.real(arg)
                if not os.path.isfile(r):
                    self.send("550 No such file")
                    continue
                self.send("150 Here it comes")
                c = self.data()
                if not c:
                    continue
                with open(r, "rb") as f:
                    while True:
                        d = f.read(65536)
                        if not d:
                            break
                        try:
                            c.sendall(d)
                        except OSError:
                            break
                c.close()
                self.send("226 Done")
            elif verb == "STOR":
                r, _ = self.real(arg)
                if os.path.isdir(r) or not os.path.isdir(os.path.dirname(r)):
                    self.send("553 Cannot write there")
                    continue
                self.send("150 Go on")
                c = self.data()
                if not c:
                    continue
                with open(r, "wb") as f:
                    while True:
                        d = c.recv(65536)
                        if not d:
                            break
                        f.write(d)
                c.close()
                self.send("226 Stored")
            elif verb in ("DELE", "RMD", "MKD"):
                r, p = self.real(arg)
                try:
                    if verb == "DELE":
                        if os.path.isdir(r):
                            raise OSError
                        os.unlink(r)
                    elif verb == "RMD":
                        os.rmdir(r)
                    else:
                        os.mkdir(r)
                    self.send('257 "%s" made' % p if verb == "MKD" else "250 Done")
                except OSError:
                    self.send("550 Cannot")
            elif verb == "RNFR":
                r, _ = self.real(arg)
                if os.path.exists(r):
                    self.rnfr = r
                    self.send("350 And to?")
                else:
                    self.send("550 No such file")
            elif verb == "RNTO":
                r, _ = self.real(arg)
                if not self.rnfr or os.path.exists(r):
                    self.send("553 Cannot")
                else:
                    os.rename(self.rnfr, r)
                    self.send("250 Renamed")
                self.rnfr = None
            elif verb == "SIZE":
                r, _ = self.real(arg)
                if os.path.isfile(r):
                    self.send("213 %d" % os.path.getsize(r))
                else:
                    self.send("550 No such file")
            elif verb == "MDTM":
                r, _ = self.real(arg)
                if os.path.isfile(r):
                    self.send("213 " + time.strftime("%Y%m%d%H%M%S", time.gmtime(os.path.getmtime(r))))
                else:
                    self.send("550 No such file")
            elif verb == "ABOR":
                self.send("226 Aborted")
            else:
                self.send("502 Not done here")


class Server(threading.Thread):
    def __init__(self, root, user, password, anon, mlsd, epsv, port):
        super().__init__(daemon=True)
        self.root, self.user, self.password = os.path.abspath(root), user, password
        self.anon, self.mlsd, self.epsv, self.log = anon, mlsd, epsv, []
        self.lst = socket.socket()
        self.lst.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        self.lst.bind(("0.0.0.0", port))
        self.lst.listen(8)
        self.port = self.lst.getsockname()[1]

    def run(self):
        while True:
            c, _ = self.lst.accept()
            Session(self, c).start()


def start(root, user, password, anon=False, mlsd=True, epsv=True, port=0):
    s = Server(root, user, password, anon, mlsd, epsv, port)
    s.start()
    return s


if __name__ == "__main__":
    s = start(sys.argv[1], sys.argv[3], sys.argv[4], port=int(sys.argv[2]))
    print("ftp on port", s.port, flush=True)
    s.join()
