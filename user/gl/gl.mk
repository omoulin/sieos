# gl.mk - OpenGL ES (docs/gl.md), an add-on: Mesa (MIT licence) built with
# libposix, its EGL, softpipe (the processor draws) and virgl
# (QEMU's 3D card, through the driver user/vgpu), static; a window for its
# pictures (glwin.c) and a demo. Nothing downloaded is kept in git.
#
#   make pkg-gl     $(B)/pkg/gl.pkg: the demo
#   make gl-test    it installed and looked at in QEMU (tools/gltest.py); GPU3D=1: on QEMU's 3D card
#   make gl         the libraries for a program of one's own, in $(B)/gl
#
# Part of SIEOS. (c) Olivier Moulin. SPDX-License-Identifier: GPL-3.0-only

# (MESA_VER, MESA_SHA: user/web/deps.mk; WebKit takes the headers of the same release)
GLB       := $(B)/gl
GLMESA    := $(GLB)/mesa/_b/src
# ---- what Mesa's build runs on the host: flex, and Python's mako and yaml
MAKO_URL  := https://files.pythonhosted.org/packages/9e/38/bd5b78a920a64d708fe6bc8e0a2c075e1389d53bef8413725c63ba041535/mako-1.3.10.tar.gz
MAKO_SHA  := 99579a6f39583fa7e5630a28c3c1f440e4e97a414b80372649c0ce338da2ea28
MKSAFE_URL := https://files.pythonhosted.org/packages/7e/99/7690b6d4034fffd95959cbe0c02de8deb3098cc577c67bb6a24fe5d7caa7/markupsafe-3.0.3.tar.gz
MKSAFE_SHA := 722695808f4b6457b320fdc131280796bdceb04ab50fe1795cd540799ebe1698
PYYAML_URL := https://files.pythonhosted.org/packages/05/8e/961c0007c59b8dd7729d542c61a4d537767a59645b82a0b521206e1e25c2/pyyaml-6.0.3.tar.gz
PYYAML_SHA := d76623373421df22fb4cf8817020cbb7ef15c725b9d5e45f17e189bfc384190f
FLEX_SHA  := e87aae032bf07c26f85ac0ed3250998c37621d95f8bd748b31f15b33c45ee995
$(WKT)/py.stamp:
	$(call fetch,$(MAKO_URL),mako-1.3.10.tar.gz,$(MAKO_SHA))
	$(call fetch,$(MKSAFE_URL),markupsafe-3.0.3.tar.gz,$(MKSAFE_SHA))
	$(call fetch,$(PYYAML_URL),pyyaml-6.0.3.tar.gz,$(PYYAML_SHA))
	rm -rf $(WKT)/py && mkdir -p $(WKT)/py
	tar xzf .hosttools/dl/mako-1.3.10.tar.gz -C $(WKT)/py --strip-components=1 mako-1.3.10/mako
	tar xzf .hosttools/dl/markupsafe-3.0.3.tar.gz -C $(WKT)/py --strip-components=2 markupsafe-3.0.3/src/markupsafe
	tar xzf .hosttools/dl/pyyaml-6.0.3.tar.gz -C $(WKT)/py --strip-components=2 pyyaml-6.0.3/lib/yaml
	touch $@
$(WKT)/bin/flex:
	$(call fetch,https://github.com/westes/flex/releases/download/v2.6.4/flex-2.6.4.tar.gz,flex-2.6.4.tar.gz,$(FLEX_SHA))
	rm -rf $(WKT)/src/flex && mkdir -p $(WKT)/src/flex $(@D) && tar xzf .hosttools/dl/flex-2.6.4.tar.gz -C $(WKT)/src/flex --strip-components=1
	cd $(WKT)/src/flex && ./configure -q --disable-shared CFLAGS='-O1 -D_GNU_SOURCE -std=gnu11 -w' >/dev/null && \
	    $(MAKE) -s -C src flex >/dev/null
	cp $(WKT)/src/flex/src/flex $@ && rm -rf $(WKT)/src/flex

# ---- Mesa: EGL without a window system (surfaceless), OpenGL ES 2 and 3 and
# OpenGL, the softpipe and virgl drivers; no LLVM, no Vulkan, no shader cache
$(GLB)/mesa.stamp: user/gl/mesa.patch user/gl/virgl_sieos.c include/mk/gpu3d.h user/gl/gl.mk $(wildcard user/gl/compat/*.h user/gl/compat/*/*) $(WB)/stamp/zlib $(SYSROOT)/usr/lib/libc++.a $(SYSROOT)/usr/lib/libc.a | \
    $(WKT)/py.stamp $(WKT)/bin/flex $(WKT)/bin/meson $(WKT)/bin/ninja $(WKT)/bin/bison
	$(call fetch,https://archive.mesa3d.org/mesa-$(MESA_VER).tar.xz,mesa-$(MESA_VER).tar.xz,$(MESA_SHA))
	rm -rf $(GLB)/mesa && mkdir -p $(GLB)/mesa && tar xJf .hosttools/dl/mesa-$(MESA_VER).tar.xz -C $(GLB)/mesa --strip-components=1
	patch -s -d $(GLB)/mesa -p1 < user/gl/mesa.patch
	cp user/gl/virgl_sieos.c $(GLB)/mesa/src/gallium/winsys/virgl/vtest/virgl_vtest_socket.c
	cd $(GLB)/mesa && export PYTHONPATH=$(CURDIR)/$(WKT)/py && \
	$(PKGENV) $(MESON) setup _b --cross-file $(CURDIR)/$(WB)/cross.txt --prefix=/usr --libdir=lib --buildtype=release -Db_ndebug=true \
	    -Ddefault_library=static -Db_staticpic=false --wrap-mode=nofallback \
	    -Dc_args="-ffunction-sections -fdata-sections -I$(CURDIR)/user/gl/compat -I$(CURDIR)/include" -Dcpp_args="-ffunction-sections -fdata-sections -I$(CURDIR)/user/gl/compat -I$(CURDIR)/include" \
	    -Dplatforms= -Degl-native-platform=surfaceless -Dgallium-drivers=softpipe,virgl -Dvulkan-drivers= -Dvulkan-layers= \
	    -Dglx=disabled -Degl=enabled -Dgbm=disabled -Dgles1=disabled -Dgles2=enabled -Dopengl=true -Dglvnd=disabled -Dllvm=disabled \
	    -Dshader-cache=disabled -Dxmlconfig=disabled -Dexpat=disabled -Dzstd=disabled -Dvalgrind=disabled -Dlibunwind=disabled \
	    -Dlmsensors=disabled -Dbuild-tests=false -Dvideo-codecs= -Dtools= -Dgallium-va=disabled -Ddisplay-info=disabled \
	    -Dspirv-tools=disabled > ../mesa-setup.log && \
	$(PKGENV) $(NINJA) -C _b -j $(or $(WK_JOBS),$(shell nproc)) > ../mesa-build.log || { tail -20 ../mesa-*.log; exit 1; }
	touch $@
# the libraries, and what a program links: $(GL_LIBS), with the C++ compiler
GL_LIBS   := -Wl,--gc-sections -Wl,--start-group $(GLMESA)/egl/libEGL.a $(GLMESA)/mesa/glapi/es2api/libGLESv2.a \
             $(GLMESA)/gallium/targets/dri/libgallium-$(MESA_VER).a -Wl,--end-group -lz -lm
GL_CFLAGS  = -O2 -Wall -Wextra -Iinclude -Iuser/gl -I$(GLB)/mesa/include
$(GLB)/%.o: user/gl/%.c user/gl/glwin.h include/mk/atlas.h $(GLB)/mesa.stamp
	$(WB)/bin/cc $(GL_CFLAGS) -c $< -o $@
gl: $(GLB)/mesa.stamp $(GLB)/glwin.o
$(GLB)/gldemo: $(GLB)/gldemo.o $(GLB)/glwin.o $(SYSROOT)/usr/lib/crt1.o
	$(WB)/bin/c++ -o $@ $(filter $(GLB)/%.o,$^) $(GL_LIBS) && $(LLVM)/bin/llvm-strip $@
$(PKGDIR)/gl.pkg: $(GLB)/gldemo $(B)/vgpu.elf user/gl/gldemo.app tools/pkg.py
	@mkdir -p $(@D)
	$(PKG) build $@ gl $(PKGVER) --summary "OpenGL (Mesa): a 3D demo in a window" --dir /lib/gl --file $(GLB)/gldemo /bin/gldemo 755 --file $(B)/vgpu.elf /bin/vgpu 755 \
	    --file $(GLB)/mesa/licenses/MIT /lib/gl/COPYING.mesa 644 --file user/gl/gldemo.app /etc/apps/gldemo.app 644
$(GLB)/gltex: tests/gl/gltex.c $(GLB)/glwin.o $(GLB)/mesa.stamp $(SYSROOT)/usr/lib/crt1.o
	$(WB)/bin/cc $(GL_CFLAGS) -c $< -o $@.o && $(WB)/bin/c++ -o $@ $@.o $(GLB)/glwin.o $(GL_LIBS) && $(LLVM)/bin/llvm-strip $@
gl-test: all $(PKGDIR)/gl.pkg $(GLB)/gltex
	rm -f $(B)/test.img && $(B)/host/mkfs.siefs -s 128M -L SIEOS -d $(B)/rootfs $(B)/test.img >/dev/null
	$(PKG) install $(B)/host/siefs $(B)/test.img $(PKGDIR)/gl.pkg
	$(B)/host/siefs $(B)/test.img put $(GLB)/gltex /bin/gltex && $(B)/host/siefs $(B)/test.img chmod 755 /bin/gltex
	python3 tools/gltest.py $(SMP) $(B)/screens $(B)/test.img $(subst $(B)/disk.img,$(B)/test.img,$(QEMU)) $(SCREEN) \
	    $(if $(GPU3D),-device virtio-gpu-gl-pci -display egl-headless,-display none) -serial stdio
.PHONY: gl gl-test
