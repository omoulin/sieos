# Files: here and on other computers

Part of SIEOS. (c) Olivier Moulin. SPDX-License-Identifier: GPL-3.0-only

`/bin/files` (`user/files/`) does what can be done with files, with the
same commands for this computer's folders, **Windows / Samba shares (SMB2)**
and **FTP servers**. The desktop's Files window ([desktop.md](desktop.md))
uses it for everything that changes files: it runs it as you, so what you
may not do, it may not either.

```
files ls PLACE                  its entries: d|f, size, time (s since 1970), name
files stat PLACE                the same for one
files cp [-n] FROM... TO        copies (folders with all they hold); -n: keeps what is there
files mv [-n] FROM... TO        moves: renamed on one server, else copied then removed
files rm [-r] PLACE...          removes (-r: a folder and all it holds)
files mkdir PLACE...            new folders
files cat PLACE                 a file on the terminal
files places                    the saved places (~/.files)
files save NAME PLACE [PASSWORD]  saves a place, with its password if given
files forget NAME               forgets it
```

A **place** is a path (`/home/alice/x`, `~/x`, or relative), or a URL:

```
smb://[DOMAIN;][USER[:PASSWORD]@]HOST[:PORT]/SHARE/PATH    smb://HOST/ lists the server's shares
ftp://[USER[:PASSWORD]@]HOST[:PORT]/PATH                   no user: anonymous
```

with `%XX` for the bytes a URL cannot hold (`smb://bob:my%20pass@nas/docs`).
A password not in the place is the saved one for that server and user;
else the terminal asks (a server is never tried with no password: a failed
login may count against the account). Copies between any two places work:
`files cp smb://nas/docs/report.pdf ftp://bob@web/site/`.

## SMB (`smb.c`)

SMB2, the dialects 2.0.2 and 2.1, over TCP (445). The login is NTLMv2
(MS-NLMP) inside SPNEGO, with the NTLM MIC over the three messages and
SPNEGO's `mechListMIC`; once logged in every message is signed
(HMAC-SHA-256) and every answer's signature checked. A server's shares are
listed through its `srvsvc` pipe (DCE/RPC, NetrShareEnum level 1): the
folders, not the hidden ones (`IPC$`, `C$`). No user: a guest login. Not
done: SMB 1, SMB 3's encryption (a share that requires it is refused, and
says so), Kerberos, DFS. One connection per server and user, kept between
commands; one the server dropped is made again once.

The NTLM hashes, MD4 and HMAC-MD5, are `lib/md5.c` (checked against RFC
1320, 1321, 2202 and the NTLM test values by `make net-crypto-test`).

## FTP (`ftp.c`)

RFC 959 in passive mode (EPSV, else PASV), binary transfers, the list from
MLSD (RFC 3659) when the server has it, else LIST in the Unix `ls -l` form.
Plain FTP only: **the password and the files go unencrypted** (the window
says so); no FTPS.

## The window's helpers

The Files window runs `files -S` twice, as the logged-in user: one on the
console `atlas#1001` (listings of other computers, the saved places,
passwords), one on `atlas#1002` (copies, moves, removals, new folders), so
a long copy never holds up browsing. The window writes a command a line,
words between tabs; each answer ends with a line of one `\x1e` byte. While
copying, `progress<TAB>DONE<TAB>ALL<TAB>NAME` lines say how far; *Stop*
sends SIGINT, and the file being copied is removed rather than left half
written. A server that wants a password answers `ask<TAB>pass<TAB>PLACE`:
the window asks you, gives it to both helpers (`pass HOST USER PASSWORD`,
kept until the window closes) and runs the command again; *Remember* saves
it in `~/.files`, which only you may read.

## Tests

`make files-test` boots SIEOS, logs in as a user and drives `files`
against servers on the host written for the test: `tools/ftpserver.py`
(one server with MLSD and EPSV, one with only LIST and PASV, anonymous)
and `tools/smbserver.py` (SMB2 with NTLMv2 checked as Windows does: the
NT proof, both MICs; signing required, every request's signature checked).
Both were first checked against the host's `curl` and `smbclient` (list,
get, put, rename, folders, share list, a wrong password refused). Files
go both ways and between the two servers and are compared byte for byte
on the host. `make gui-test` drives the window (choosing with Ctrl+click,
copy, paste, rename, a new folder, delete, cut and Replace, hidden files,
the filter) and connects it to an FTP server. SMB has not been tried
against a real Windows or Samba server yet.
