# music.mk - The music player (docs/music.md), an add-on package: its window,
# its engine, FFmpeg's decoders (ffmpeg.mk), user/lib's HTTP and TLS client
# over libposix's sockets.
#
#   make pkg-music     $(B)/pkg/music.pkg
#   make music-test    songs in every format played in QEMU and heard
#
# Part of SIEOS. (c) Olivier Moulin. SPDX-License-Identifier: GPL-3.0-only

include user/music/ffmpeg.mk
MUS_LIB := user/lib/http.c user/lib/tls.c user/lib/x509.c lib/sha2.c lib/aead.c lib/aes.c lib/x25519.c lib/pubkey.c lib/chacha20.c
MUS_OBJ := $(addprefix $(MB)/,music.o engine.o net.o draw.o $(notdir $(MUS_LIB:.c=.o)))
MUS_F   := -O2 -Wall -Wextra -I$(MB)/inc -Iuser/music -Iinclude -I$(FF)
$(MB)/inc.stamp: tests/net/tlsmk.h user/lib/net.h
	@mkdir -p $(MB)/inc && cp user/lib/net.h $(MB)/inc/net.h
	sed 's/^char \*file_get.*/&\nlong strnum(const char *s);/' tests/net/tlsmk.h > $(MB)/inc/mk.h
	touch $@
$(MB)/music.o $(MB)/engine.o $(MB)/net.o $(MB)/draw.o: $(MB)/%.o: user/music/%.c user/music/music.h user/music/music.mk include/sieos/ui.h $(MB)/inc.stamp $(MB)/ffmpeg.stamp | $(WB)/toolchain.stamp $(SYSROOT)/usr/lib/libc.a
	$(WB)/bin/cc $(MUS_F) -c $< -o $@
define mus_lib
$(MB)/$(notdir $(1:.c=.o)): $(1) include/mk/crypto.h $(MB)/inc.stamp | $(WB)/toolchain.stamp $(SYSROOT)/usr/lib/libc.a
	cp $(1) $(MB)/inc/ && $(WB)/bin/cc -O2 -I$(MB)/inc -Iinclude -Ilib -c $(MB)/inc/$(notdir $(1)) -o $$@
endef
$(foreach f,$(MUS_LIB),$(eval $(call mus_lib,$(f))))
$(MB)/music: $(MUS_OBJ) $(MB)/ffmpeg.stamp $(WB)/libui-posix.a $(SYSROOT)/usr/lib/libc.a $(SYSROOT)/usr/lib/crt1.o
	$(WB)/bin/cc -o $@ $(MUS_OBJ) $(FF_LIBS) $(WB)/libui-posix.a -lm && $(LLVM)/bin/llvm-strip $@
$(PKGDIR)/music.pkg: $(MB)/music user/music/music.app user/music/radios.m3u tools/pkg.py
	@mkdir -p $(@D)
	$(PKG) build $@ music $(PKGVER) --summary "The music player: MP3, M4A, FLAC, Ogg, Opus, radios" --dir /lib/music --file $(MB)/music /bin/music 755 \
	    --file user/music/radios.m3u /lib/music/radios.m3u 644 --file $(FF)/COPYING.LGPLv2.1 /lib/music/COPYING.ffmpeg 644 --file user/music/music.app /etc/apps/music.app 644
# songs: those of songs/ (one's own, not in git nor in the repository), and
# songs.m3u, their names and order: what the player has when its list is empty
SONGS := $(wildcard songs/*.mp3 songs/*.m4a songs/*.flac songs/*.ogg songs/*.opus)
$(PKGDIR)/songs.pkg: songs/songs.m3u $(SONGS) tools/pkg.py
	@mkdir -p $(@D)
	$(PKG) build $@ songs $(PKGVER) --summary "Songs for the music player" --dir /lib/music --dir /lib/music/songs \
	    $(foreach f,songs/songs.m3u $(SONGS),--file $(f) /lib/music/songs/$(notdir $(f)) 644)
# music-test: tools/musictest.py (the songs made here by ffmpeg; screenshots in $(B)/screens-music)
music-test: all $(PKGDIR)/music.pkg
	rm -f $(B)/test.img && $(B)/host/mkfs.siefs -s 128M -L SIEOS -d $(B)/rootfs $(B)/test.img >/dev/null
	$(PKG) install $(B)/host/siefs $(B)/test.img $(PKGDIR)/music.pkg
	python3 tools/musictest.py $(SMP) $(B)/host $(B)/screens-music $(B)/test.img $(subst $(B)/disk.img,$(B)/test.img,$(QEMU)) $(SCREEN) -display none -serial stdio
.PHONY: music-test
