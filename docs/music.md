# Music

Part of SIEOS. (c) Olivier Moulin. SPDX-License-Identifier: GPL-3.0-only

`/bin/music` is the music player: a window with the time, a spectrum, an
equalizer and a playlist, in the desktop's look. It plays files and
internet radios. It is an add-on package ([packages.md](packages.md)):
`pkg install music`, or `make pkg-music`, then `pkg install music.pkg`.

![the player by day](screens/music.png)

## Playing

**Music** in the menu, a song opened in Files or from the sia strip, or:

```sh
music                                  # the window, with the last playlist (when it is empty: the songs in ~/Music, or those that came with SIEOS)
music song.mp3 "a name with spaces.m4a" ~/Music/album list.m3u
music https://host/radio.mp3           # a radio
music -t song.flac                     # plays without a window (-n: decodes only, silent)
```

One player runs at a time: what a second `music` is given goes to the first.

| It plays | In |
|---|---|
| MP3 (and MP2) | `.mp3`, radios |
| AAC, Apple Lossless (ALAC) | `.m4a` `.m4b` `.mp4`, `.aac`, radios (AAC) |
| FLAC | `.flac`, `.ogg` |
| Vorbis, Opus | `.ogg` `.oga` `.opus` |
| PCM: 8 to 32 bits, float, A-law, mu-law | `.wav` `.aif` `.aiff` |

Songs protected by DRM, and radios that only have HLS (`.m3u8` made of
pieces), are not played.

| Key | What it does |
|---|---|
| Z X C V B | previous, play, pause, stop, next (Space: pause) |
| Left, Right | 5 seconds back, on |
| + - or the wheel over the top | the volume |
| S, R, E, L | shuffle, repeat (no, all, one), the equalizer shown or not, open a file |
| Up, Down, Enter, Del | in the list: choose, play, remove |

A click on the time shows what is left instead. A keyboard's or a headset's
media keys work too ([audio.md](audio.md)).

**The equalizer** has ten bands (60 Hz to 16 kHz, 20 dB up or down), a
preamplifier and ten presets; the curve is the true gain at each frequency.
**Radio** has the stations of `/lib/music/radios.m3u` and of one's own
`~/.music/radios.m3u` (`#EXTINF:0,Name`, then its address), and *An
address...*. `.m3u`, `.m3u8` and `.pls` lists are read; *List, Save as...*
writes an `.m3u`. `~/.music` keeps the playlist and the settings.

![by night, with a preset](screens/music-night.png)

**Songs that come with the system:** eight, by Olivier Moulin, made in the
Reaper DAW driven through an MCP server of the same author, under CC BY 4.0
([songs/LICENSE.md](../songs/LICENSE.md)): free to reuse with credit. They are in the
source's `songs/` folder with their list, `songs.m3u`, and make the package
`songs` (`/lib/music/songs`): it is on every image (disk, USB key, SD card),
and `pkg install songs` gets it from the repository. Songs added to the
folder and the list come too; `make PKGS= usb` makes an image without any.
The player shows them when its list and `~/Music` are empty; *Add, The
songs that came with SIEOS* adds them to a list.

## How it works

```
  a file ─────────────────┐
  net.c: HTTP(S), 512 KiB ┴► demuxer ► decoder ► 48 kHz stereo ► equalizer ► balance, volume ► audiod
         ahead, titles          (FFmpeg)        (swresample)                        └► the spectrum
```

- **Decoders** (`user/music/ffmpeg.mk`): FFmpeg 9.1, a signed release
  pinned by its SHA-256, built with only these decoders, without its
  programs, network or video (LGPL 2.1 or later; its licence is in
  `/lib/music`). `/bin/music` is 1.8 MB with them.
- **The engine** (`engine.c`) is a thread. It keeps 200 ms of sound ahead of
  what is heard, by what audiod answers (`AUDIO_WRITE`, `w[2]`), so the
  volume and the equalizer act at once; a song starts with 100 ms in hand.
  The next song goes on in the same stream. Too loud after the equalizer:
  bent above 90%, not cut.
- **The spectrum** is of what is heard at that moment: 2048 samples, 28 bars
  from 50 Hz to 16 kHz, 30 times a second.
- **Radios** (`net.c`): `user/lib`'s HTTP and TLS client (certificates
  checked) over libposix's sockets. Titles announced in the stream
  (`Icy-MetaInt`) are shown. When the network is late, it waits for a
  second of sound.
- **The window** (`music.c`, `draw.c`): two canvases and the toolkit's list
  ([ui.md](ui.md)). The font has ASCII only: accents are dropped, other
  scripts show as `?`.

## Test

`make music-test` (`tools/musictest.py`; needs `ffmpeg` on the host to make
the songs): two tones, one on each side, in eight files (MP3, AAC in M4A,
ALAC, FLAC, 24-bit WAV, Vorbis, Opus, AAC), each found in what QEMU's sound
card recorded: its length, its sides, no gap and no click; a file that is no
song refused; a radio served by the test, with its title; then the window:
play, pause, the volume, the next song, a song whose name has spaces opened
from the desktop's strip, closing.
