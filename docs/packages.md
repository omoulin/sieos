# Add-on packages

Part of SIEOS. (c) Olivier Moulin. SPDX-License-Identifier: GPL-3.0-only

The base system is what every disk, USB key and SD card starts with: the
kernel, the servers, the desktop, the shell and the everyday programs
(`cc`, `make`, `git`, `ssh`, `mail`, `sia`...), 3.6 MiB of files. What is
big, or only some people want, is an **add-on package** instead: one file,
installed when wanted, removed exactly.

| Package | What it installs | Package file (x86-64) | Installed |
|---|---|---|---|
| `web` | the browser: `/bin/web` (WPE WebKit), WebKit's process names linked to it, the DejaVu fonts and their configuration, the MIME types, the toolbar and start page, Web.app; Mesa is inside, for pages on the 3D card | 36.9 MiB | 106 MiB |
| `python` | `/bin/python` (MicroPython), Python.app, the examples in `/src/python` | 184 KiB | 385 KiB |
| `scriptures` | `/bin/scriptures`, its fonts (DejaVu Sans Mono and bold), Scriptures.app | 542 KiB | 941 KiB |
| `doom` | `/bin/doom` ([doom.md](doom.md)), Freedoom's levels, Doom.app | 10.0 MiB | 28.0 MiB |
| `music` | `/bin/music` ([music.md](music.md)): the player, its decoders, Music.app, a few radios | 0.8 MiB | 1.8 MiB |
| `songs` | eight songs by Olivier Moulin, from `songs/` in the source: what the player shows first ([music.md](music.md)); the same on both architectures | 38.2 MiB | 38.2 MiB |
| `gl` | `/bin/gldemo`: OpenGL (Mesa) in a window ([gl.md](gl.md)), its app; `/bin/vgpu`, the driver of QEMU's 3D card | 3.9 MiB | 17.6 MiB |
| `model` | the assistant's model in `/models` (SmolLM2-360M), the same on both architectures | 367 MiB | the same |
| `model-large` | a larger model for the assistant (SmolLM2-1.7B), the same on both architectures: better answers, about three times slower; optional, on no image. It replaces `model` | 1,007 MiB | the same |

**The larger model**: `pkg install model-large` downloads it, then removes
the package `model`; the assistant, if it is running, starts again with it.
Both are on the disk until the new one is whole and checked, so it needs
about 1.1 GB free; a download that fails leaves `model` as it was.
Installing `model` (from its file) goes back. A model file copied to
`/models` by hand is left there, and not used while the larger one is.

A desktop entry (`/etc/apps/*.app`) comes with its package: Web.app is in
the menu only when `web` is installed. A command of
a package that is not installed says which package it is in
(`/etc/pkg.cmds`):

    $ python
    python: not installed: it comes with the add-on package python (pkg install python)

and `sia` without a model names the `model` package.

## The repository

Packages are published at **https://www.sieos.org/repo**, one folder for
each architecture. On SIEOS:

```sh
pkg search              # what the repository has (pkg search browser: those with that word)
pkg install python      # by name, as root
pkg upgrade             # every installed package it has a newer version of (pkg upgrade python: one)
```

## The Packages window

*Packages* in the desktop's menu (`/bin/packages`, `user/packages`) does the
same with the mouse: the repository's packages and the installed ones, a
filter, **Install**, **Upgrade**, **Remove**, **Upgrade all**, **From a
file...** and **Refresh**; a double click installs or upgrades.

![the Packages window](screens/packages.png)

It runs `/bin/pkg` and reads what it prints, so there is one installer.
Looking is done as you; a change asks for root's password each time (it is
handed to the accounts server, which starts `pkg` as root, as `su` does;
wiped at once), unless you are root. `pkg -p` adds the `progress N` lines
its bar follows. Closing the window does not cut an installation short.
A program installed is in the desktop's menu at once.

## The repository's folder

The folder `repo/` of the source is that site folder, as it is served:

    repo/x86_64/packages.txt               the index
    repo/x86_64/python-20261218.pkg        a package, compressed (the format below)
    repo/arm64/...

```sh
make repo                       # publish into repo/, both architectures (python, scriptures, songs; doom, gl, music and web once they are built)
make REPOPKGS=python repo       # only that one (what else is in repo/ stays)
rsync -av --delete-after repo/ HOST:SITE/repo/    # then put it on the web server
```

`make repo` (`tools/pkg.py repo`) compares each package with the published
one: the same content keeps its version and file, so nothing is downloaded
again for nothing; other content replaces it, under a higher version
(`20261218.1` when the day's is taken). It checks every package in the
folder, then writes the index:

    SIEOS-REPO 1
    pkg NAME VERSION SIZE FILESIZE SHA256 FILE SUMMARY
    end

`SIZE` is what it installs, `FILESIZE` and `SHA256` the package file's.
`pkg` fetches the index each time (nothing is cached) over HTTPS, the
server's certificate checked, and refuses a package whose SHA-256 is not the
index's. The packages are not signed: whoever can write to the web server
decides what is installed. Over an older version, the new package is
downloaded whole and checked before the old one is removed: a failed
download leaves the old one working. Versions are compared number by
number; `pkg` never goes back to an older one by itself.

`/etc/pkg.conf` names another repository (a mirror, one's own), in one line:

    repo https://host/path

`model` is not published: every image has it. It is installed from a file,
or put on the disk by `make` (below). `model-large` is published, but GitHub
refuses files over 100 MB: its package file is in `.gitignore`, and only the
index is in git. `make REPOPKGS=model-large repo` (with the model in
`models/`, [llm.md](llm.md)) makes it again in a fresh clone, before the
`rsync`; a `make repo` without it takes it out of the index, and says so.

## Making and installing them

```sh
make repo                          # publish them (above)
make pkg-python                    # build/pkg/python.pkg (also pkg-web, pkg-scriptures, pkg-model)
make images                        # every image, with every package: the PC's disk and USB key, the Pi 4's and
                                   # Pi 5's cards, the arm64 disk; then checks that they all hold the same
make usb                           # one image, every package on it too (also sdcard, newdisk, pkg-disk)
make usb IMGXZ=                    # without the compressed copy (.img.xz) beside the image (also sdcard)
make usb PKGS="web python"         # only those packages; PKGS= : the base system alone
make PKGS=web pkg-disk             # onto the existing build/disk.img (never while QEMU runs on it)
```

Every image has the same apps: `APPS` in the Makefile is the one list, and
`make images-check` (`tools/imgcheck.py`) fails if an image lacks a package,
a program, a menu entry, a song, a model or a font that another has, or has another
version of it, or a program other than the last one built. Only what a PC alone can use is left out on arm64: `acpid`,
`i2chid`, `ipts` and the UEFI installer.

`make all` builds the `python` and `scriptures` packages (they are small);
`web` needs WebKit built first (`make webkit`, [webkit-plan.md](webkit-plan.md)),
`model` the model file in `models/` ([llm.md](llm.md); `PKGMODEL=` another).
The old switches still work: `WEB=1` is `PKGS=web`, `USBMODEL=1` and
`SDMODEL=1` are `PKGS=model`.

On SIEOS, root uses `/bin/pkg`:

```sh
pkg install python                       # from the repository
pkg install /tmp/python.pkg              # from a file
pkg install https://host/pkg/web.pkg     # or downloaded (http:// or https://, user/lib/http.c)
pkg list                                 # name, version, size of each installed package
pkg remove web                           # exactly what it installed
```

A first `pkg install` reads the package as it arrives (a download is not
stored first), checks each file's SHA-256 against the manifest, and if anything
is wrong (a damaged or cut-short package, a file it cannot write) removes
what it had written: nothing is left half-installed. It refuses to replace
a file of the base system. Installing a package already there replaces the
installed version.

## The format

A package (`tools/pkg.py` makes it, shows it and installs it into a SieFS
image on the host; `user/pkg/pkg.c` reads it on SIEOS) is a text manifest,
then the files' data:

    SIEOS-PKG 1
    name python
    version 20261018
    size 394106
    summary Python (MicroPython), with examples
    dir /src/python
    file 755 392560 d47f5454...a802 /bin/python
    file 644 182 366c4a72...a774 /etc/apps/python.app
    link /bin/web /usr/libexec/wpe-webkit-2.0/WPEWebProcess
    end

`size` is the bytes it installs; `summary`, optional, the line `pkg search`
shows; `replaces NAME` lines, optional, name packages that go once this one
is installed (and installing one of those removes this one); `dir` lines are made if missing; each
`file` gives its mode, size, SHA-256 and path; `link` a symbolic link.
Then each file's data in the manifest's order, in pieces of 1 MiB (the
last one shorter), each with a 4-byte little-endian header: its stored
length, bit 31 set when stored as is, else a zlib stream of the piece
(pieces keep the memory small on both sides; a file whose first pieces do
not shrink, a model, is stored as is).

What a package installed is recorded in `/etc/pkg/NAME`: its manifest,
with only the `dir` lines of the directories it made. `pkg remove` undoes
the record, last line first: its files and links, then those directories
if they are empty. A file two packages carry (the fonts `web` and
`scriptures` share) stays until the last of them goes.

## Tests

`make repo-test` (`tools/repotest.py`) serves a copy of `repo/` from the
host and runs `pkg` on SIEOS against it: search, install by name, upgrade,
damaged, swapped and cut-short packages, a cut-short index. `make py-test`
installs from a URL and a file. `make pkg-gui-test` (`tools/pkgguitest.py`)
uses the Packages window: a wrong password, install, upgrade, a damaged
package, remove, the window closed meanwhile, no repository.

## Sizes

`make budget` ([budgets.md](budgets.md)) checks the package files too.
Base images before and after the packages were split out (real data, the
images are sparse): the USB key 14.3 MiB -> 13.1 MiB, the Pi 4 card
10.5 MiB -> 9.5 MiB; the base system's files 4.8 MiB -> 3.6 MiB. A key
made with `WEB=1` used to carry the browser in its base; it is now the
`web` package's 33 MiB, only on the keys that ask for it.
