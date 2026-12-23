# SIEOS

A small, fast microkernel operating system written from scratch in C, for
**x86-64** and **AArch64** (QEMU, Raspberry Pi 4 and 5). It has its own file
system (SieFS), its own C compiler (sicc), a desktop laid out as BeOS's was, its
own network stack with TLS 1.3 and 1.2, and an AI assistant (sia) that runs a
language model on the machine or talks to an OpenAI-compatible service.
GPL-3.0. All the code is new.

| | x86-64 (QEMU, KVM) | AArch64 (QEMU `virt`, emulated) |
|---|---|---|
| Kernel | 56 KB | 86 KB |
| Boot to the first prompt | 0.08-0.11 s | 0.11 s |
| RAM in use after boot, logged in | 3.1 MiB | 3.3 MiB |
| Message round trip (IPC) | 0.45 µs | 5.3 µs (emulated) |
| 40 clients calling one server, per call | 0.44 µs on 1 CPU, 0.51 on 16 | |
| Desktop session | 3.6-3.9 MiB | 14 MiB (8 MiB is QEMU's screen) |
| Assistant, SmolLM2-1.7B (4-bit) | 37 tok/s on 4 CPUs, 55 on 8 | NEON; Pi 5 estimate 5-9 tok/s |

Documentation map: [docs/index.md](docs/index.md). What works where:
[docs/status.md](docs/status.md).

## Quick start (x86-64)

Needs `gcc`, `make`, `python3` and `qemu-system-x86_64` (KVM is used when
`/dev/kvm` is writable).

```sh
make            # the kernel, the servers, the host tools, the disk image build/disk.img
make run        # QEMU: a window with the desktop, a sound card heard here, and this terminal (serial console)
make run SMP=8 MEM=8G    # 8 CPUs, 8 GiB (default: 4 CPUs, 4 GiB)
make run-nox    # no screen at all: this terminal only
```

**First start:** a new disk has no account. The window shows the welcome
screen: choose root's password, create your account (passwords of 8
characters or more), "Create accounts", and you are logged in. With no
screen (`make run-nox`) the first start happens on the terminal.
[docs/accounts.md](docs/accounts.md).

**Leaving:** log in as root and type `poweroff` (it writes everything to
the disk first). The QEMU window can be resized; the picture is scaled.

**Your files** live on `build/disk.img` (3 GiB, sparse): `make` and
`make clean` keep it; `make newdisk` makes a fresh one (yours is lost),
`make distclean` removes everything. From the host:
`build/host/siefs build/disk.img ls /` (also `cat`, `put`, `get`, `attr`,
`find`) and `build/host/fsck.siefs build/disk.img`.

The QEMU command `make run` uses (without the window options):

```sh
qemu-system-x86_64 -smp 4 -m 4G -accel kvm -cpu host -no-reboot \
    -kernel build/kernel.bin -initrd "build/init.elf,build/con.elf,build/vblk.elf,build/fs.elf" \
    -drive file=build/disk.img,if=none,id=d0,format=raw -device virtio-blk-pci,drive=d0,disable-modern=on \
    -netdev user,id=n0 -device virtio-net-pci,netdev=n0,disable-modern=on,addr=5 \
    -chardev stdio,id=s0,signal=off -serial chardev:s0
```

## A PC from a USB key (x86-64, UEFI)

```sh
make usb        # build/sieos-usb.img (and .img.xz, compressed): write it to a USB key (it erases the key)
make run-usb    # try it in QEMU first, with UEFI firmware
make usb-test   # the automatic test: first start, files, second boot, the key checked
```

The PC starts SIEOS's own UEFI loader from the key (Secure Boot off), and
SIEOS uses the key as its disk: what you write stays on it. How to write the
key safely and start a PC from it: [docs/usb.md](docs/usb.md). From the key,
the desktop's **Install SIEOS** puts it on the PC's NVMe drive, into free
space beside your other systems or onto a whole drive, with an entry in the
firmware's boot menu ([docs/install.md](docs/install.md), `make install-test`).
The USB stack itself (xHCI, hubs, disks, keyboards and mice, `make
usb-dev-test`): [docs/usb-stack.md](docs/usb-stack.md).

## Quick start (AArch64 and the Raspberry Pi)

Everything for AArch64 is built by sicc alone, into `build-arm64/`. The
emulators come from `.hosttools/` if they are not installed.

```sh
make ARCH=arm64 run         # QEMU virt: the desktop (ramfb, virtio keyboard and tablet)
make ARCH=arm64 run-nox     # the same, this terminal only
make ARCH=arm64 run-pi4     # QEMU's Raspberry Pi 4 (screen; no USB input yet: serial console)
make ARCH=arm64 PI=4 sdcard                 # a card image for a real Pi 4 (PI=5: a Pi 5)
```

The processor is emulated on a PC, so it is several times slower.
Details: [docs/arch.md](docs/arch.md); the Pis, the card, the serial
console and what to check on a real board:
[docs/raspberrypi.md](docs/raspberrypi.md).

## How it works

A **microkernel**: the kernel only manages memory, threads on every CPU,
time, and **messages** between programs; it delivers hardware interrupts as
messages too. Everything else is an ordinary program, a **server**, that a
crash takes down alone: init starts it again in about a millisecond, and
its clients carry on by themselves.

```
 programs   sh, fetch, ssh, git, python, make, cc ...   (any user)
               │ messages (the kernel copies them, stamped with the sender's identity)
 servers    init  con  vblk  fs  auth  login  atlas  netd  vnet  wifid  siad
               │
 kernel     portable core: memory, threads, scheduler, messages, quotas
            + one architecture: x86-64 or AArch64
               │
 hardware   CPUs, RAM, disk, screen, keyboard, network card, serial port
```

| Server | Role | Started |
|---|---|---|
| `init` | the supervisor: starts and restarts every server | by the kernel |
| `con` | the console: serial port, keyboard, mouse | at boot |
| `vblk` | the disk driver: virtio, the Pi's SD card, NVMe, a USB key | at boot |
| `fs` | the file server (SieFS), checks permissions | at boot |
| `login`, `auth` | the text login; the accounts server (passwords) | at boot; auth on demand |
| `atlas` | the desktop | at boot |
| `vnet`, `netd` | the network card's driver; TCP/IP, DHCP, DNS | on demand |
| `siad` | the assistant | on demand |
| `sshd` | the SSH server ([docs/ssh.md](docs/ssh.md)) | at boot, if `/etc/ssh/sshd_config` exists |

On-demand servers start the first time a program asks for them and stop
after a quiet period (network 10 min, assistant 15, accounts 5). The full
tour, file by file, with the crash and on-demand mechanisms:
[docs/kernel.md](docs/kernel.md).

## What is inside

- **Kernel** ([docs/kernel.md](docs/kernel.md), [docs/arch.md](docs/arch.md)):
  SMP with a lock per piece of shared data (a run queue per CPU, the IPC
  path lock-light), a scheduler that tells P-cores from E-cores (speed
  first: background work on E-cores), tickless time, threads,
  floating-point and vector state saved only for threads that use it,
  thread-local storage, signals (Ctrl-C stops the running program; programs
  may catch it, Python as `KeyboardInterrupt`), memory quotas, processor features reported to
  programs, interrupts on any CPU (shared lines), pages zeroed on
  allocation, W^X.
- **SieFS** ([docs/siefs.md](docs/siefs.md)): copy-on-write B+tree, two
  superblocks, checksums in every pointer (a crash leaves the old or the
  new state, never a mix), small files inside the tree, attributes with an
  index (`find key=value`), several volumes (a home can be one), and
  snapshots: a read-only picture of a volume that costs a few blocks,
  browsable in `.snapshots`, taken hourly and with `snap`; each user's
  home encrypted (ChaCha20-Poly1305, its key wrapped by their password). Tested with about
  6,000 simulated power cuts, snapshot operations among them.
- **Users** ([docs/accounts.md](docs/accounts.md)): Argon2id passwords,
  groups, permissions enforced by the file server with the identity the
  kernel stamps on every message; `passwd`, `su`, `useradd`, `userdel`.
- **The desktop** ([docs/desktop.md](docs/desktop.md)): laid out as
  BeOS's was, in SIEOS's colours: windows with title tabs (terminals as
  you, an editor, Files, the assistant, Settings, Mail), the Deskbar (menu, apps,
  clock), 4 workspaces, and the sia strip (Ctrl+Space) to find a file,
  start an app or ask sia. One process, no redraw when nothing happens.
- **Network** ([docs/net.md](docs/net.md)): TCP/IP, DHCP, DNS, HTTP, TLS 1.3
  (and 1.2, ECDHE + AEAD only) with certificate checking; `fetch URL` (also `curl`, `wget`), `ping`,
  `host`, `ifconfig`, `netstat`, `traceroute`, `nc`; a firewall (`firewall`,
  Settings > Firewall: incoming blocked unless allowed); a VPN client, WireGuard
  and OpenVPN (`vpn`, Settings > VPN: [docs/vpn.md](docs/vpn.md)). The cards: virtio,
  Intel e1000/e1000e (any QEMU `-nic user` works).
- **SSH** ([docs/ssh.md](docs/ssh.md)): `ssh`, `ssh-keygen` and `sshd`,
  interoperable with OpenSSH (Ed25519 keys, chacha20-poly1305).
- **Files**: copy, move, rename, delete, new folders, between this computer, Windows / Samba shares (SMB2, NTLMv2, signed) and FTP servers: the Files window and `files`.
- **Mail**: IMAP, POP3 and SMTP over TLS, several accounts, attachments, Trash and Sent, pinned self-signed certificates: the Mail window and `mail`.
- **sia, the assistant** ([docs/sia.md](docs/sia.md)): below.
- **sicc, the C compiler** ([docs/cc.md](docs/cc.md)): below.
- **make** ([docs/make.md](docs/make.md)): `/bin/make` builds C projects on
  SIEOS with `/bin/cc` (pattern rules, variables, functions, `-n -k -B -C`);
  SIEOS's own hello, sh and make build there.
- **Python** ([docs/python.md](docs/python.md)): `/bin/python` is
  MicroPython (the prompt, scripts, files and `os`, sockets and TLS,
  json, re, hashlib...), also in the desktop's menu; an add-on package.
- **Add-on packages** ([docs/packages.md](docs/packages.md)): the base
  system stays small (3.6 MiB of files); the browser, Python, Scriptures
  and the assistant's model are packages. `make images` makes every image
  (PC, USB key, Raspberry Pi 4 and 5) with all of them; `pkg install` on SIEOS.
- **git** ([docs/git.md](docs/git.md)): `/bin/git`, written for SIEOS in
  git's own formats (clone, commit, diff, log, branches, pull, push over
  git:// and HTTPS), and a Git window on the desktop.

## The assistant: sia

`sia QUESTION`, `sia` (a conversation), or Ctrl+Space then Tab on the desktop. It runs a
language model on this machine with our engine ([docs/llm.md](docs/llm.md):
GGUF models, AVX2/AVX-VNNI kernels on x86-64, NEON and `sdot` on AArch64),
or uses any OpenAI-compatible service:

```sh
sia config backend=remote                     # as root; backend=local to come back
sia config url=https://api.example.com/v1
sia config api_model=MODEL_NAME
sia config api_key=YOUR_KEY                   # kept in a root-only file
```

The default local model, SmolLM2-360M (8-bit, 386 MB), is the same on every
image; `make model` copies it to `/models`. `pkg install model-large`, on
SIEOS, puts SmolLM2-1.7B (4-bit, 1 GB) in its place: slower but better at answering;
the assistant is limited to 4.5 GiB by the kernel and stops when unused.

sia remembers: conversations are saved per user (in `/var/sia`, private to
each user) and continue after a restart or a reboot (`sia list`,
`sia resume N`, `sia new`, `sia forget`). A long conversation is compacted:
the model replaces its older turns by short notes. It also keeps a few facts
about you, only with your OK (`sia memory`, `sia remember "..."`).
Details, configuration and the assistant's memory: [docs/sia.md](docs/sia.md).

## The compiler: sicc

One program (`cc/`) that preprocesses, compiles, assembles and links C11
(plus the GNU extensions SIEOS uses) for **x86-64 and AArch64**, with its
own optimizer, assemblers and linker. It builds all of SIEOS, compiles
itself (byte-identical stages, on both architectures), and compiles SIEOS
about 15 times faster than gcc. It runs on SIEOS too, as `/bin/cc`, with
`/bin/make` ([docs/make.md](docs/make.md)). Details: [docs/cc.md](docs/cc.md).

## Make targets

| Target | What it does |
|---|---|
| `make` | build everything for `ARCH` (default x86_64) and the disk image |
| `make run` / `run-nox` | run in QEMU with a window / with this terminal only |
| `make run-pi4` | (ARCH=arm64) run on QEMU's Raspberry Pi 4 |
| `make sdcard PI=4\|5` | (ARCH=arm64) a card image for a real Pi |
| `make usb` / `run-usb` / `usb-test` | a USB key image for UEFI PCs / it in QEMU (OVMF) / its test |
| `make model` | copy the assistant's model to the disk (`MODEL=` another file of `models/`) |
| `make newdisk` | a fresh disk (your files on it are lost) |
| `make repo` | publish the add-on packages in `repo/`, the folder served as https://www.sieos.org/repo ([docs/packages.md](docs/packages.md)) |
| `make pkg-web` / `pkg-python` / `pkg-scriptures` / `pkg-doom` / `pkg-gl` / `pkg-music` / `pkg-songs` / `pkg-model` | an add-on package in `build/pkg` ([docs/packages.md](docs/packages.md)); `usb`, `sdcard` and `newdisk` install them all, `PKGS="web python"` only those |
| `make images` | every image, with every package, checked to hold the same apps; the key's and the cards' compressed too (`.img.xz`) |
| `make budget` | the size of each part against its limit ([docs/budgets.md](docs/budgets.md)); every build checks it |
| `make clean` / `distclean` | remove the build (keeping your disk) / everything |
| `make test` | first start, logins, permissions, files, disk check, second boot, crash recovery |
| `make crash-test` | only the crash recovery: servers killed while they work |
| `make gui-test` | the desktop through QEMU's monitor: first start, windows (move, resize, zoom, minimize, workspaces), Files, editor, the sia strip, apps, assistant (a stand-in), Settings |
| `make gui-test-real` | the same with the real assistant and its default model |
| `make kernel-test` | floating point and vector state, thread-local variables, quotas, P-core/E-core placement (`pcores=N`) |
| `make sig-test` | signals: caught, ignored, process groups, interrupted waits; Ctrl-C on the console and in Python; `kill` |
| `make ipc-bench` | the IPC round trip and 40 clients calling one server (`SMP=1, 4, 8, 16`) |
| `make demand-test` | servers started on demand, stopped when idle, calls racing a stop |
| `make sia-test` | the assistant: answers, two conversations, restart (`CPU64=max` on arm64: `sdot`) |
| `make sia-mem-test` | the assistant's memory ([docs/sia.md](docs/sia.md)) |
| `make net-test` / `net-crypto-test` | the network end to end / its crypto against official vectors |
| `make ssh-test` | ssh and sshd against OpenSSH, both ways |
| `make repo-test` | the package repository: `pkg search`, `install NAME`, `upgrade`, damaged packages refused |
| `make pkg-gui-test` | the Packages window: install, upgrade, remove, root's password, a damaged package |
| `make py-test` | `/bin/python`: its package (`pkg install` from a URL and a file, a damaged one refused, `pkg remove`), `-c`, scripts, files, modules, the prompt, sockets and TLS |
| `make vpn-test` | `/bin/vpn` against the Linux kernel's WireGuard and real `openvpn` servers (no root needed) |
| `make files-test` | `/bin/files` against an FTP and an SMB2 server on the host: files both ways and between them, checked byte for byte |
| `make mail-test` | Mail (the window and `/bin/mail`) against IMAP, POP3 and SMTP servers on the host, over TLS |
| `make pi4-test` | (ARCH=arm64) the boot and crash test on QEMU's Pi 4 |
| `make pi4-sdbench`, `make sdhci-bench` | (ARCH=arm64) SD card speed: on QEMU's Pi 4, and on a PCI SD controller with DMA (`SDCAPS`, `SDBSIZE`, `SDMIB`) |
| `make siefs-tools` / `siefs-test` / `siefs-freestanding` | SieFS host tools / its tests / a freestanding build check |
| `make crypto-test` | BLAKE2b, ChaCha20, Argon2, Poly1305, Ed25519, SHA-1 against official vectors; zlib against the host's |
| `make cc` / `cc-test` / `cc-bootstrap` / `cc-bench` | sicc / its tests / self-compilation / speed vs gcc |
| `make cc-sieos` | all of SIEOS (x86-64) built by sicc, then the boot and crash tests |
| `make cc-sieos-test` / `make-test` | `/bin/cc` on SIEOS / `/bin/make` there, with SIEOS's own programs |
| `make git-test` | `/bin/git` against host git (git daemon, http-backend): clone, commit, push, pull, merge; host `git fsck` of SIEOS's repositories |
| `make cc-a64-test` / `cc-a64-bootstrap` | sicc's AArch64 tests / self-compilation, emulated |
| `make llm` / `llm-test` / `llm-neon-test` / `llm-bench` / `llm-freestanding` | the engine's host tools / tests / NEON tests / speed / freestanding check |

Options: `ARCH=x86_64|arm64`, `SMP=`, `MEM=`, `DISK=`, `B=` (build
directory), `CPU64=cortex-a72|max` (the emulated ARM processor).

## Limits

- **Kernel:** a server thread handles one message at a time (40 clients
  of one server: 0.44 µs per call on 1 CPU, 0.76 on 4, 0.52 on 8, 0.51 on
  16; with the old single kernel lock: 0.43, 2.4, 3.3, 3.2); P-cores and
  E-cores tested in QEMU only (`pcores=N`).
- **Desktop:** text apps only (in terminals); up to 256 files, 23
  projects, 8 terminals and one open file at a time.
- **Files:** up to 1 s of changes can be lost if the file server crashes
  (`sync` reports it).
- **Network:** IPv4 only; TLS 1.3 and 1.2 only (in 1.2, ECDHE with AEAD ciphers only).
- **Raspberry Pi:** Ethernet and Wi-Fi (the CYW43455, open and WPA2) are
  written but untested on hardware (QEMU emulates neither); no USB on the
  Pi 5 yet; real boards not yet tried.
- **The target laptop** (UEFI, NVMe, NVIDIA): planned
  ([docs/ai-plan.md](docs/ai-plan.md)).

## Roadmap

Done: microkernel, SieFS, disk, users, supervisor, on-demand servers,
the desktop, network and TLS, sia (local and remote), sicc (x86-64 and AArch64),
AArch64 port (QEMU, Raspberry Pi 4 in QEMU, card images); sicc and make
running on SIEOS. Next: the assistant's memory, the laptop (UEFI, NVMe,
USB, NVIDIA compute), the Pis on real boards (USB, Ethernet).
Details: [docs/status.md](docs/status.md).

## License

(c) Olivier Moulin. SIEOS is free software under the GNU General
Public License, version 3 only (GPL-3.0-only): see [LICENSE](LICENSE).
The songs in `songs/` are under CC BY 4.0: see [songs/LICENSE.md](songs/LICENSE.md).
