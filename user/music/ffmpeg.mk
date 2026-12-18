# ffmpeg.mk - FFmpeg's decoders for the music player (docs/music.md): only
# sound, only what the player plays, no programs, no network (the player
# has its own: net.c), static, from a pinned release (LGPL 2.1 or later).
# Nothing downloaded is kept in git.
#
# Part of SIEOS. (c) Olivier Moulin. SPDX-License-Identifier: GPL-3.0-only

FF_VER  := 9.1
FF_SHA  := 1a4d394ae63d190a526cd052eb4415c156b5c5e2df37efab41a7de0b8fde2433
MB      := $(B)/music
FF      := $(MB)/ffmpeg
FF_DEC  := mp3float mp2float aac aac_latm alac flac vorbis opus pcm_s16le pcm_s16be pcm_s24le pcm_s24be pcm_s32le pcm_f32le pcm_u8 pcm_alaw pcm_mulaw
FF_DMX  := mp3 aac mov flac ogg wav aiff
FF_PAR  := mpegaudio aac aac_latm flac vorbis opus
FF_LIBS := $(FF)/libavformat/libavformat.a $(FF)/libavcodec/libavcodec.a $(FF)/libswresample/libswresample.a $(FF)/libavutil/libavutil.a
FF_ASM  := $(if $(filter arm64,$(ARCH)),,--x86asmexe=$(CURDIR)/$(WKT)/bin/nasm)
comma   := ,
space   := $(subst ,, )
# (ARCH: FFmpeg's makefiles have one of their own; ours, given to make, would replace it)
$(MB)/ffmpeg.stamp: user/music/ffmpeg.mk | $(WB)/toolchain.stamp $(SYSROOT)/usr/lib/libc.a $(if $(FF_ASM),$(WKT)/bin/nasm)
	$(call fetch,https://ffmpeg.org/releases/ffmpeg-$(FF_VER).tar.xz,ffmpeg-$(FF_VER).tar.xz,$(FF_SHA))
	rm -rf $(FF) && mkdir -p $(FF) && tar xJf .hosttools/dl/ffmpeg-$(FF_VER).tar.xz -C $(FF) --strip-components=1
	cd $(FF) && ./configure --enable-cross-compile --target-os=linux --arch=$(if $(filter arm64,$(ARCH)),aarch64,x86_64) \
	    --cc=$(CURDIR)/$(WB)/bin/cc --ld=$(CURDIR)/$(WB)/bin/cc --ar=$(CURDIR)/$(LLVM)/bin/llvm-ar --ranlib=$(CURDIR)/$(LLVM)/bin/llvm-ranlib \
	    --nm=$(CURDIR)/$(LLVM)/bin/llvm-nm --strip=$(CURDIR)/$(LLVM)/bin/llvm-strip --host-cc=gcc $(FF_ASM) --pkg-config=false \
	    --enable-static --disable-shared --disable-everything --disable-autodetect --disable-programs --disable-doc --disable-network \
	    --disable-avdevice --disable-avfilter --disable-swscale --disable-debug --enable-small --optflags=-O2 --disable-iconv \
	    --enable-decoder=$(subst $(space),$(comma),$(FF_DEC)) --enable-demuxer=$(subst $(space),$(comma),$(FF_DMX)) \
	    --enable-parser=$(subst $(space),$(comma),$(FF_PAR)) > configure.log 2>&1 || { tail -20 configure.log; exit 1; }
	$(MAKE) -C $(FF) ARCH=$(if $(filter arm64,$(ARCH)),aarch64,x86) > $(FF)/make.log 2>&1 || { grep -E 'error' $(FF)/make.log | head; exit 1; }
	touch $@
