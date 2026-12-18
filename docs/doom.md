# Doom

Part of SIEOS. (c) Olivier Moulin. SPDX-License-Identifier: GPL-3.0-only

`/bin/doom` is Doom in a window of the desktop: id Software's engine as
[doomgeneric](https://github.com/ozkl/doomgeneric) has it, with SIEOS's
window, keys and sound. It is an add-on package ([packages.md](packages.md)):
`make pkg-doom`, then `pkg install doom.pkg` (or `pkg install doom`, from
the repository). It comes with the levels of
[Freedoom](https://freedoom.github.io) (Phase 1), which are free.

![Freedoom's first level in its window](screens/doom.png)

## Playing

**Doom** in the menu, or `doom` in a terminal, with the engine's own
options (`doom -warp 1 3 -skill 4`).

| Key | What it does |
|---|---|
| arrows | walk and turn (Shift: run; Alt: sideways) |
| , . | step left, right |
| Ctrl | fire |
| Space | open a door, push a switch |
| 1 .. 7 | the weapons |
| Tab | the map |
| Esc | the menu: new game, save, load, sound volume, quit |

While its window has the keyboard, the desktop's shortcuts rest (Ctrl is
the trigger, so Ctrl+W must not close the game); Super+L still locks the
screen. A click on another window gives them back.

Settings and saved games are in `~/.doom`.

**Other game data**: the original's (`doom.wad`, `doom2.wad`, the shareware
`doom1.wad`...) in `~/doom` or `~` is found before Freedoom's;
`-iwad FILE` names one.

There is **no music** (the sound effects are there), no mouse, and no
network game.

## How it is built

`user/doom/doom.mk` fetches doomgeneric at a pinned commit and Freedoom's
release, both checked against their SHA-256; nothing downloaded is in git.
It is an ordinary program for musl, linked with libposix (as the browser),
so it needs the same toolchain (`.hosttools/wk`, fetched by the build).

| File | What it is |
|---|---|
| `user/doom/sieos.c` | the window (`mk/atlas.h`), the keys, the clock, which game data |
| `user/doom/sound.c` | the sound effects: 16 channels mixed by a thread, to the `audio` port |
| `user/doom/SDL_mixer.h` | empty: the engine's sound code includes it |

The engine draws 320 x 200 pixels; they are stretched to the window at 4:3,
as the monitors of its time showed them.

A game needs to know that a key is held, and when it is released. The
console sends each change as `EV_RAWKEY` (`mk/proto.h`), and the desktop
passes it, as `ATW_RAWKEY`, to a window that asked with
`ATLAS_WIN_RAWKEYS` and has the keyboard; such a window gets no typed
characters.

## Licences

The engine is GPL-2.0-or-later, so `/bin/doom`, with our GPL-3.0 parts, is
GPL-3.0. Freedoom's data is under a BSD licence; its text and its credits
are in `/lib/doom`.

## The test

`make doom-test` (`tools/doomtest.py`) installs the package on a test disk
and plays in QEMU: the level is on the screen, Up walks while it is held
and stops when released, Ctrl fires and the shot is heard, Ctrl+W does not
close the game, its close box ends it, and the settings are saved.
