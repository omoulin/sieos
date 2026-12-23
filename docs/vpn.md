# VPN: WireGuard and OpenVPN

Part of SIEOS. (c) Olivier Moulin. SPDX-License-Identifier: GPL-3.0-only

`/bin/vpn` (`user/vpn/`) connects the whole computer to a private network
through one encrypted tunnel, to a **WireGuard** or an **OpenVPN** server,
with the file the server's administrator hands out. On the desktop:
**Settings > VPN**. A client only: SIEOS is not a VPN server.

```
vpn [status]              the connection: its state, address, traffic
vpn list                  the connections kept, in /etc/vpn
vpn up NAME               connects (in the background)
vpn down                  disconnects
vpn run NAME              connects in the foreground, saying what it does
vpn import FILE [NAME]    keeps a WireGuard .conf or an OpenVPN .ovpn file
vpn remove NAME           forgets it
vpn login NAME USER       the user and password an OpenVPN server asks for
vpn genkey                a WireGuard key pair: private, then public
```

```
# vpn import office.conf
vpn: office kept (WireGuard)
# vpn up office
vpn: office connected, address 10.9.0.2
```

Only root changes anything (Settings asks for root's password); anyone may
look (`vpn`). One tunnel at a time. A tunnel is not started at boot.

What goes in is what the server gives (`AllowedIPs`; OpenVPN's routes, or
everything with `redirect-gateway`); names are then resolved by the
tunnel's DNS server if it has one. The local network stays reachable
directly. **If the connection is lost, traffic goes out the ordinary way**
until `vpn` has it back (it tries again after 2 s, then 4, up to 60): there
is no "kill switch" (a firewall rule matches addresses, not the way a packet
goes, so it cannot be one).

## How it works

The tunnel is a third interface of netd's ([net.md](net.md)), beside the one
in use. `vpn` holds it (`NET_TUN` in `mk/proto.h`): it gives netd the
address, routes and DNS, then waits. A packet for the tunnel's networks is
handed to it; it seals the packet and sends it to the server through an
ordinary socket. What comes back is opened, checked (its source must be one
the server may send from) and given to netd, which receives it as from a
network. Many packets go in one message, both ways, so the cost is mostly
the cipher's.

The holder keeps the tunnel until it ends or root ends it (`vpn down`); a
`vpn` whose tunnel was ended is told so (`-ESHUTDOWN`) and stops, and cannot
end the one that came after. netd looks every 2 s whether the holder still
lives. If netd starts again, `vpn` connects again.

`/etc/vpn` is root's only (0700): `NAME.conf`, `NAME.ovpn`, `NAME.auth`
(see `vpn(5)`, `man/5/vpn.5`). A tunnel's own packets pass the firewall's
"out" rules like any others, and so does what goes through it; what comes
in through it is blocked unless a rule allows it.

## WireGuard (`wg.c`)

The whole client side of the protocol: the Noise IKpsk2 handshake (X25519,
ChaCha20-Poly1305, BLAKE2s), the preshared key, cookies from a server under
load, new keys every 2 minutes, keepalives, the replay window. The file is
wg-quick's: `PrivateKey`, `Address`, `DNS`, `MTU`; `PublicKey`,
`PresharedKey`, `Endpoint`, `AllowedIPs`, `PersistentKeepalive`. Others
(`PostUp`...) are not looked at: **no command in the file is ever run**.
One peer; if there are several, the file is meant for a mesh or a server.

## OpenVPN (`ovpn.c`)

The protocol of OpenVPN 2.4 to 2.6 in tun mode, over UDP or TCP:

- TLS 1.3 or 1.2 for the control channel (`user/lib/tls.c`), the server's
  certificate checked against the file's `ca` (never the web's roots), and
  `remote-cert-tls server`, `verify-x509-name`; our certificate with an RSA,
  P-256 or P-384 key; `auth-user-pass`; `tls-auth` and `tls-crypt`.
- Data in AES-256-GCM, AES-128-GCM or ChaCha20-Poly1305, as the server
  chooses; new keys when it asks (hourly by default) without a pause.
- Several `remote` lines are tried in turn.

Files named in the `.ovpn` (`ca ca.crt`...) are put in it at import, so the
kept file is whole. Not done, and said at import or when connecting: `tap`,
`tls-crypt-v2`, static keys (`secret`), CBC ciphers, compression, IPv6,
proxies, encrypted private keys (`openssl pkey -in KEY -out PLAIN`). No
script the file names is run.

Client certificates are only in `vpn`: it links `tls.c` and `pubkey.c`
compiled with them (`user/lib/tlsfull.c`, `lib/pksign.c`), the other TLS
programs do without (and stay as small).

## Tests

`make vpn-test` runs three parts at the same time, each in a user and network
namespace of its own (no root needed), with real servers: the Linux
kernel's WireGuard; `openvpn` over UDP (`tls-crypt`, EC and RSA
certificates, TLS 1.3); `openvpn` over TCP (`tls-auth`, TLS 1.2, a
password, all traffic, new keys every 20 s). In each a web server behind the
tunnel says which address it sees, a DNS server behind it names it, and
4 MiB come down whole. Also: a wrong server key, name or password; the
connection still there after idling, and after `down` and `up` at once.
`VPNTEST_PART=wg` (`udp`, `tcp`) runs one part, `VPNTEST_LOGS=DIR` keeps the
servers' logs. Without an `openvpn` (in `$PATH`, or unpacked in
`build/host/vpn`), the OpenVPN parts say SKIP.

`make net-crypto-test` has BLAKE2s's and the signatures' vectors; `make
gui-test` goes through the Settings page.
