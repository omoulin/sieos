# doom.mk - Doom (docs/doom.md), an add-on package: id Software's engine as
# doomgeneric has it (GPL 2 or later), from a pinned commit, with
# our window, keys and sound (sieos.c, sound.c), built with libposix; and
# Freedoom's game data (BSD licence). Nothing downloaded is kept in git.
#
#   make pkg-doom     $(B)/pkg/doom.pkg
#   make doom-test    it installed and played a little in QEMU (tools/doomtest.py)
#
# Part of SIEOS. (c) Olivier Moulin. SPDX-License-Identifier: GPL-3.0-only

DG_REV  := e257a09527062bfb986b6e5e0780839b6cbd5b71
DG_SHA  := 26f8f60daa6c6e4d3c01e5eac9fb700d592dede803d13ac848154ff356b2a2e7
FD_VER  := 0.13.0
FD_SHA  := 3f9b264f3e3ce503b4fb7f6bdcb1f419d93c7b546f4df3e874dd878db9688f59
DB      := $(B)/doom
DG      := $(DB)/src/doomgeneric
DOOM_C  := dummy am_map doomdef doomstat dstrings d_event d_items d_iwad d_loop d_main d_mode d_net f_finale f_wipe \
           g_game hu_lib hu_stuff info i_cdmus i_endoom i_joystick i_scale i_sound i_system i_timer memio m_argv m_bbox \
           m_cheat m_config m_controls m_fixed m_menu m_misc m_random p_ceilng p_doors p_enemy p_floor p_inter p_lights \
           p_map p_maputl p_mobj p_plats p_pspr p_saveg p_setup p_sight p_spec p_switch p_telept p_tick p_user r_bsp \
           r_data r_draw r_main r_plane r_segs r_sky r_things sha1 sounds statdump st_lib st_stuff s_sound tables v_video \
           wi_stuff w_checksum w_file w_main w_wad z_zone w_file_stdc i_input i_video doomgeneric
DOOM_F  := -O2 -fno-strict-aliasing -fwrapv -DNORMALUNIX -DLINUX -DSNDSERV -D_DEFAULT_SOURCE -DFEATURE_SOUND \
           -DDOOMGENERIC_RESX=320 -DDOOMGENERIC_RESY=200 -I$(DG) -Iuser/doom -Iinclude
$(DB)/src.stamp:
	$(call fetch,https://codeload.github.com/ozkl/doomgeneric/tar.gz/$(DG_REV),doomgeneric-$(DG_REV).tar.gz,$(DG_SHA))
	rm -rf $(DB)/src && mkdir -p $(DB)/src && tar xzf .hosttools/dl/doomgeneric-$(DG_REV).tar.gz -C $(DB)/src --strip-components=1
	touch $@
$(DB)/wad.stamp:
	$(call fetch,https://github.com/freedoom/freedoom/releases/download/v$(FD_VER)/freedoom-$(FD_VER).zip,freedoom-$(FD_VER).zip,$(FD_SHA))
	rm -rf $(DB)/wad && mkdir -p $(DB)/wad && python3 -m zipfile -e .hosttools/dl/freedoom-$(FD_VER).zip $(DB)/wad
	touch $@
# (the engine's own warnings are upstream's: -w; ours are shown)
$(DB)/%.o: $(DB)/src.stamp | $(WB)/toolchain.stamp $(SYSROOT)/usr/lib/libc.a
	$(WB)/bin/cc $(DOOM_F) -w -c $(DG)/$*.c -o $@
# (doomgeneric leaves out reading and writing the settings file, "#if ORIGCODE": put back)
$(DB)/m_config.o: $(DB)/src.stamp user/doom/doom.mk | $(WB)/toolchain.stamp $(SYSROOT)/usr/lib/libc.a
	sed 's/^#if ORIGCODE/#if 1/' $(DG)/m_config.c > $(DB)/m_config.c
	$(WB)/bin/cc $(DOOM_F) -w -c $(DB)/m_config.c -o $@
$(DB)/sieos.o $(DB)/sound.o: $(DB)/%.o: user/doom/%.c $(DB)/src.stamp include/mk/atlas.h user/doom/doom.mk | $(WB)/toolchain.stamp $(SYSROOT)/usr/lib/libc.a
	$(WB)/bin/cc $(DOOM_F) -Wall -Wextra -c $< -o $@
$(DB)/doom: $(DOOM_C:%=$(DB)/%.o) $(DB)/sieos.o $(DB)/sound.o $(SYSROOT)/usr/lib/libc.a $(SYSROOT)/usr/lib/crt1.o
	$(WB)/bin/cc -o $@ $(filter $(DB)/%.o,$^) -lm && $(LLVM)/bin/llvm-strip $@
$(PKGDIR)/doom.pkg: $(DB)/doom $(DB)/wad.stamp user/doom/doom.app tools/pkg.py
	@mkdir -p $(@D)
	$(PKG) build $@ doom $(PKGVER) --summary "Doom, with Freedoom's levels" --dir /lib/doom --file $(DB)/doom /bin/doom 755 \
	    --file $(DB)/wad/freedoom-$(FD_VER)/freedoom1.wad /lib/doom/freedoom1.wad 644 \
	    --file $(DB)/wad/freedoom-$(FD_VER)/COPYING.txt /lib/doom/COPYING.freedoom 644 \
	    --file $(DB)/wad/freedoom-$(FD_VER)/CREDITS.txt /lib/doom/CREDITS.freedoom 644 \
	    --file user/doom/doom.app /etc/apps/doom.app 644
# doom-test: started, walked, fired (heard), closed (tools/doomtest.py; screenshots in $(B)/screens)
doom-test: all $(PKGDIR)/doom.pkg
	rm -f $(B)/test.img && $(B)/host/mkfs.siefs -s 128M -L SIEOS -d $(B)/rootfs $(B)/test.img >/dev/null
	$(PKG) install $(B)/host/siefs $(B)/test.img $(PKGDIR)/doom.pkg
	python3 tools/doomtest.py $(SMP) $(B)/screens $(B)/test.img $(subst $(B)/disk.img,$(B)/test.img,$(QEMU)) $(SCREEN) -display none -serial stdio
.PHONY: doom-test
