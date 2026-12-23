# SIEOS - build and run.
#   make            build the kernel (build/kernel.bin) and the programs (build/*.elf)
#   make run        run in QEMU: a window (VGA screen + keyboard) and this terminal (serial)
#                   (SMP=8 MEM=2G: the number of CPUs and the memory; default 4 and 256M)
#   make run-nox    run in this terminal only
#   make test       boot, type a few commands, check the answers (and that files persist),
#                   then kill servers while they work and check that everything carries on
#   make crash-test only that second part
#   make newdisk    recreate build/disk.img from rootfs/ (DISK=64M: its size); your files on it are lost
#   make PKGS="web python" newdisk   (or usb, sdcard) with add-on packages: web (the browser, about 90 MB;
#                   WebKit built first: make webkit), python, scriptures, model (docs/packages.md)
#   make pkg-web    (pkg-python, pkg-scriptures, pkg-model) a package: $(B)/pkg/NAME.pkg
#   make STACKCHECK=1  a kernel that measures its stacks' deepest use (shown at power off)
#   make ARCH=arm64 DIAG_TEST=n   a kernel that faults on purpose after boot step n (tests the Pi's boot-step screen)
#   make budget     the size of each part against its limit (tools/budget.txt, docs/budgets.md)
#   make images     every image (PC disk, USB key, Pi 4, Pi 5, arm64 disk), all with the same apps
#   make clean
#
# Part of SIEOS. (c) Olivier Moulin. SPDX-License-Identifier: GPL-3.0-only

# the build directory: build/ (x86-64), build-arm64/ (another one: B=...)
.DEFAULT_GOAL := all             # (arch.mk files define rules before "all")
B       := build$(if $(filter-out x86_64,$(ARCH)),-$(ARCH))
# our C compiler (defined early: rules below list it as a prerequisite)
SICC      := $(B)/host/sicc
SICC_SRC  := util lex pp parse ir opt vecreg ra emit emit_a64 asm link main
.SECONDEXPANSION:                 # lets user/$$*/$$*.c name a program's source
CFLAGS  := -std=gnu11 -O2 -Wall -Wextra -ffreestanding -fno-stack-protector -fno-pic \
           -fno-asynchronous-unwind-tables -fno-tree-loop-distribute-patterns \
           -mgeneral-regs-only -Iinclude
# Kernel: the portable core (kernel/) and one processor's part
# (kernel/arch/$(ARCH)/, described by its arch.mk: objects, flags, linker script).
ARCH    ?= x86_64
include kernel/arch/$(ARCH)/arch.mk
KCFLAGS := $(CFLAGS) $(KARCH_CFLAGS) -Ikernel -Ikernel/arch/$(ARCH) $(if $(STACKCHECK),-DSTACKCHECK) $(if $(DIAG_TEST),-DDIAG_TEST=$(DIAG_TEST))
KHDRS   := kernel/*.h kernel/arch/$(ARCH)/*.h include/mk/*.h
UCFLAGS := $(CFLAGS) -Iuser/lib -Isiefs

KCORE   := main mem task ipc syscall vm random kprintf   # kernel/: portable
KOBJS   := $(KARCH_OBJS) $(KCORE) fmt string blake2b chacha20
UCORE   := crt0 lib                     # in every program
ULIBOBJ := fs date acct tty sig fmt string fdt pci virtio mbox gpio hidrep blake2b argon2 chacha20 sha2 aead aes x25519 ed25519 pubkey btcrypt net http tls x509 ssh sha1 zlib gpt fw md5 blake2s   # the library: a program gets only what it uses
ULIB    := $(B)/user/libsieos.a
PROGS   := con usb vblk fs init         # boot modules: loaded by QEMU with the kernel
BINS    := sh auth login acct svc atlas hello bench fsloop crash siastub ktest vnet netd fetch sia siad racey cc gfxhat gpiod gpio make ssh sshd git mail files vpn audiod play   # programs on the disk, in /bin
LINKS   := acct/passwd acct/su acct/useradd acct/userdel ssh/ssh-keygen play/rec play/vol   # other names of programs (symbolic links)
NETLINKS := ping host nslookup ifconfig netstat traceroute nc firewall curl wget   # other names of /bin/fetch (docs/net.md)
LINKS   += $(NETLINKS:%=fetch/%)
SIEFS_CORE := crc tree space fs vol crypt   # the SieFS library, linked into the file server

BINS    += unixd                        # pipes and unix sockets for libposix (docs/webkit-plan.md)
BINS    += wifi wifid                  # Wi-Fi: the command and its server (the Pis' CYW43455, the PC's AX210)
BINS    += kblight                     # a keyboard's light (the USB server's kbl.c)
BINS    += dmesg                       # the log since boot; at boot, saved to /etc/boot.log
BINS    += $(if $(filter x86_64,$(ARCH)),i2chid acpid ipts install)   # install: SIEOS onto a PC's NVMe drive (UEFI)  # laptops' I2C touchpads; ACPI: power, battery, lid, sleep
ULIBOBJ += $(if $(filter x86_64,$(ARCH)),aml)       # the AML interpreter they share
BINS    += pkg                          # add-on packages: install, remove, list (docs/packages.md)
BINS    += packages                     # ... and their window (user/packages)
BINS    += btd bt                       # Bluetooth: the server and the command
BINS    += man                          # the manual (man/, installed in /usr/share/man: tools/man.py)
BINS    := $(filter-out $(KARCH_NOBINS),$(BINS))

# ---- add-on packages (docs/packages.md; their rules: the end of this file):
# what is not in the base system. PKGS: those a new disk, key or card gets
# installed (make PKGS="web python" usb); WEB=1, USBMODEL=1, SDMODEL=1 still
# mean PKGS=web, PKGS=model. Every image has the same: APPS, all of them (songs:
# those of songs/), unless PKGS says otherwise (PKGS=: the base system).
APPS    := web gl music doom python scriptures model songs
PKGS    ?= $(if $(filter usb sdcard newdisk pkg-disk,$(MAKECMDGOALS)),$(APPS))
PKGS    := $(strip $(PKGS) $(if $(WEB),web) $(if $(USBMODEL)$(SDMODEL),model))
PKGDIR  := $(B)/pkg
PKGFILES = $(foreach p,$(PKGS),$(PKGDIR)/$(p).pkg)
PKG     := python3 tools/pkg.py

all: $(B)/kernel.bin $(PROGS:%=$(B)/%.elf) $(KARCH_EXTRA) $(B)/disk.img $(PKGDIR)/python.pkg $(PKGDIR)/scriptures.pkg
	$(if $(NOBUDGET)$(STACKCHECK)$(DIAG_TEST),,@$(BUDGET) --quiet)

# ---- size budgets (tools/budget.txt, docs/budgets.md): every build checks them
# (above; NOBUDGET=1: not, e.g. sicc's builds of x86-64); make budget prints the
# table for what was last built
BUDGET  := python3 tools/budget.py $(B) $(ARCH)
budget:
	@$(BUDGET)
.PHONY: budget

# ---- the kernel: an ELF file, then flattened into the binary QEMU loads
$(B)/kernel.elf: $(KOBJS:%=$(B)/kernel/%.o) $(KARCH_LDS) | $(TOOLDEP)
	$(TLD) -T $(KARCH_LDS) -z max-page-size=4096 --no-warn-rwx-segments -o $@ $(KOBJS:%=$(B)/kernel/%.o)
$(B)/kernel.bin: $(B)/kernel.elf | $(TOOLDEP)
	$(TOBJCOPY) -O binary $< $@
$(B)/kernel/%.o: kernel/%.c $(KHDRS) $(B)/kernel/flags $(TOOLDEP)
	@mkdir -p $(@D)
	$(TCC) $(KCFLAGS) -c $< -o $@
$(B)/kernel/%.o: kernel/arch/$(ARCH)/%.c $(KHDRS) $(B)/kernel/flags $(TOOLDEP)
	@mkdir -p $(@D)
	$(TCC) $(KCFLAGS) -c $< -o $@
$(B)/kernel/%.o: kernel/arch/$(ARCH)/%.S $(B)/kernel/flags $(TOOLDEP)
	@mkdir -p $(@D)
	$(TCC) $(KCFLAGS) -c $< -o $@
# the kernel's flags: a change (e.g. STACKCHECK=1) rebuilds it
$(B)/kernel/flags: FORCE
	@mkdir -p $(@D)
	@echo '$(KCFLAGS)' | cmp -s - $@ || echo '$(KCFLAGS)' > $@
$(B)/kernel/%.o: lib/%.c include/mk/*.h $(B)/kernel/flags $(TOOLDEP)
	@mkdir -p $(@D)
	$(TCC) $(KCFLAGS) -c $< -o $@

# ---- user programs: the program's files + the library
$(B)/%.elf: $(B)/user/%.o $(UCORE:%=$(B)/user/lib/%.o) $(ULIB) user/user.ld | $(TOOLDEP)
	$(TLD) -T user/user.ld -z max-page-size=4096 -o $@ $(UCORE:%=$(B)/user/lib/%.o) $< $(ULIB)
$(ULIB): $(ULIBOBJ:%=$(B)/user/lib/%.o) | $(TOOLDEP)
	rm -f $@ && $(TAR) rcs $@ $^
$(B)/user/%.o: user/$$*/$$*.c user/lib/mk.h include/mk/*.h $(TOOLDEP)
	@mkdir -p $(@D)
	$(TCC) $(UCFLAGS) -c $< -o $@
$(B)/user/lib/%.o: user/lib/%.c user/lib/*.h include/mk/*.h $(TOOLDEP)
	@mkdir -p $(@D)
	$(TCC) $(UCFLAGS) -c $< -o $@
$(B)/user/lib/%.o: user/lib/%.S $(TOOLDEP)
	@mkdir -p $(@D)
	$(TCC) $(UCFLAGS) -c $< -o $@
$(B)/user/lib/%.o: lib/%.c lib/*.h include/mk/*.h $(TOOLDEP)
	@mkdir -p $(@D)
	$(TCC) $(UCFLAGS) -c $< -o $@

# The file server also links the SieFS library, and knows the build date
# (no clock chip driver yet: file times are this date + the time since boot).
$(B)/fs.elf: $(B)/user/fs.o $(SIEFS_CORE:%=$(B)/user/siefs/%.o) $(UCORE:%=$(B)/user/lib/%.o) $(ULIB) user/user.ld | $(TOOLDEP)
	$(TLD) -T user/user.ld -z max-page-size=4096 -o $@ $(UCORE:%=$(B)/user/lib/%.o) $< $(SIEFS_CORE:%=$(B)/user/siefs/%.o) $(ULIB)
$(B)/user/fs.o: UCFLAGS += -DEPOCH=$(shell date +%s)
$(B)/user/siefs/%.o: siefs/%.c siefs/*.h include/mk/*.h $(TOOLDEP)
	@mkdir -p $(@D)
	$(TCC) $(UCFLAGS) -c $< -o $@

# The installer (docs/install.md): its FAT32 part, and the SieFS library with its check.
INSTALL_X := $(B)/user/install/fat.o $(SIEFS_CORE:%=$(B)/user/siefs/%.o) $(B)/user/siefs/check.o
$(B)/install.elf: $(B)/user/install.o $(INSTALL_X) $(UCORE:%=$(B)/user/lib/%.o) $(ULIB) user/user.ld | $(TOOLDEP)
	$(TLD) -T user/user.ld -z max-page-size=4096 -o $@ $(UCORE:%=$(B)/user/lib/%.o) $< $(INSTALL_X) $(ULIB)
$(B)/user/install.o $(B)/user/install/fat.o: user/install/install.h
$(B)/user/install/%.o: user/install/%.c user/install/install.h user/lib/mk.h include/mk/*.h $(TOOLDEP)
	@mkdir -p $(@D)
	$(TCC) $(UCFLAGS) -c $< -o $@

# The disk server: virtio, NVMe (nvme.c), and on arm64 also SD cards (the Raspberry Pis: sd.c).
VBLK_X  := $(B)/user/vblk/nvme.o $(if $(filter arm64,$(ARCH)),$(B)/user/vblk/sd.o $(B)/user/usb/pci.o)
$(B)/vblk.elf: $(B)/user/vblk.o $(VBLK_X) $(UCORE:%=$(B)/user/lib/%.o) $(ULIB) user/user.ld | $(TOOLDEP)
	$(TLD) -T user/user.ld -z max-page-size=4096 -o $@ $(UCORE:%=$(B)/user/lib/%.o) $< $(VBLK_X) $(ULIB)
$(B)/user/vblk/%.o: user/vblk/%.c user/vblk/*.h user/lib/mk.h include/mk/*.h $(TOOLDEP)
	@mkdir -p $(@D)
	$(TCC) $(UCFLAGS) -c $< -o $@

# The network card server: virtio; on x86-64 also Intel e1000 (e1000.c) and Realtek RTL8168h (rtl8168.c), on arm64 the Raspberry Pis' own
# Ethernet (genet.c: Pi 4; gem.c: Pi 5's RP1).
VNET_X  := $(if $(filter arm64,$(ARCH)),$(B)/user/vnet/genet.o $(B)/user/vnet/gem.o,$(B)/user/vnet/e1000.o $(B)/user/vnet/rtl8168.o)
$(B)/vnet.elf: $(B)/user/vnet.o $(VNET_X) $(UCORE:%=$(B)/user/lib/%.o) $(ULIB) user/user.ld | $(TOOLDEP)
	$(TLD) -T user/user.ld -z max-page-size=4096 -o $@ $(UCORE:%=$(B)/user/lib/%.o) $< $(VNET_X) $(ULIB)
$(B)/user/vnet.o: user/vnet/nic.h
$(B)/user/vnet/%.o: user/vnet/%.c user/vnet/nic.h user/lib/mk.h include/mk/*.h $(TOOLDEP)
	@mkdir -p $(@D)
	$(TCC) $(UCFLAGS) -c $< -o $@

# The ACPI server (x86-64) and its Surface Aggregator client (ssam.c: a Surface's battery and charger over a UART).
$(B)/acpid.elf: $(B)/user/acpid.o $(B)/user/acpid/ssam.o $(UCORE:%=$(B)/user/lib/%.o) $(ULIB) user/user.ld | $(TOOLDEP)
	$(TLD) -T user/user.ld -z max-page-size=4096 -o $@ $(UCORE:%=$(B)/user/lib/%.o) $< $(B)/user/acpid/ssam.o $(ULIB)
$(B)/user/acpid.o: user/acpid/ssam.h user/lib/aml.h
$(B)/user/acpid/%.o: user/acpid/%.c user/acpid/ssam.h user/lib/aml.h user/lib/mk.h include/mk/*.h $(TOOLDEP)
	@mkdir -p $(@D)
	$(TCC) $(UCFLAGS) -c $< -o $@

# The Wi-Fi server (wifid.c) and its chip driver: arm64 the Pis' CYW43455
# (bcm.c, over the SDIO host sdio.c), x86-64 Intel's AX210 (iwl.c, with the
# host's WPA2 handshake wpa.c); the command is an ordinary program (wifi.c).
WIFIOBJ_arm64  := wifid bcm sdio
WIFIOBJ_x86_64 := wifid iwl wpa
$(B)/wifid.elf: $(WIFIOBJ_$(ARCH):%=$(B)/user/wifi/%.o) $(UCORE:%=$(B)/user/lib/%.o) $(ULIB) user/user.ld | $(TOOLDEP)
	$(TLD) -T user/user.ld -z max-page-size=4096 -o $@ $(UCORE:%=$(B)/user/lib/%.o) $(WIFIOBJ_$(ARCH):%=$(B)/user/wifi/%.o) $(ULIB)
$(B)/wifi.elf: $(B)/user/wifi/wifi.o $(UCORE:%=$(B)/user/lib/%.o) $(ULIB) user/user.ld | $(TOOLDEP)
	$(TLD) -T user/user.ld -z max-page-size=4096 -o $@ $(UCORE:%=$(B)/user/lib/%.o) $(B)/user/wifi/wifi.o $(ULIB)
$(B)/user/wifi/%.o: user/wifi/%.c user/wifi/wifi.h user/wifi/wpa.h user/lib/mk.h include/mk/*.h $(TOOLDEP)
	@mkdir -p $(@D)
	$(TCC) $(UCFLAGS) -c $< -o $@

# The AML interpreter (user/lib/aml.c, x86-64: the touchpad, the ACPI server): small beats fast.
$(B)/user/lib/aml.o: UCFLAGS += -Os
$(B)/user/lib/fw.o: UCFLAGS += -Os      # (the firewall's rules as text: read and written now and then)

# Bluetooth (user/btd, docs/bluetooth.md): the server (its stack: hci, l2cap, smp, input; the Pis'
# UART: uart.c) and the command (user/bt).
BTD     := btd hci l2cap smp input sdp a2dp avrcp sbc rfcomm obex uart
$(B)/btd.elf: $(BTD:%=$(B)/user/btd/%.o) $(UCORE:%=$(B)/user/lib/%.o) $(ULIB) user/user.ld | $(TOOLDEP)
	$(TLD) -T user/user.ld -z max-page-size=4096 -o $@ $(UCORE:%=$(B)/user/lib/%.o) $(BTD:%=$(B)/user/btd/%.o) $(ULIB)
$(B)/user/btd/%.o: user/btd/%.c user/btd/btd.h user/lib/hidrep.h user/lib/mk.h include/mk/*.h $(TOOLDEP)
	@mkdir -p $(@D)
	$(TCC) $(UCFLAGS) -c $< -o $@

# Files (user/files): places here and on other computers (files.c), SMB2 (smb.c), FTP (ftp.c).
FILESOBJ := files smb ftp
$(B)/files.elf: $(FILESOBJ:%=$(B)/user/files/%.o) $(UCORE:%=$(B)/user/lib/%.o) $(ULIB) user/user.ld | $(TOOLDEP)
	$(TLD) -T user/user.ld -z max-page-size=4096 -o $@ $(UCORE:%=$(B)/user/lib/%.o) $(FILESOBJ:%=$(B)/user/files/%.o) $(ULIB)
$(B)/user/files/%.o: user/files/%.c user/files/files.h user/lib/net.h user/lib/mk.h include/mk/*.h $(TOOLDEP)
	@mkdir -p $(@D)
	$(TCC) $(UCFLAGS) -Os -c $< -o $@
# VPN (user/vpn): the command (vpn.c), WireGuard (wg.c), OpenVPN (ovpn.c). It links
# tls.c and pubkey.c with what only it needs (a client certificate: tlsfull.c,
# pksign.c) in place of the library's tls.o and pubkey.o.
VPNOBJ := vpn wg ovpn
$(B)/vpn.elf: $(VPNOBJ:%=$(B)/user/vpn/%.o) $(B)/user/lib/tlsfull.o $(B)/user/lib/pksign.o $(UCORE:%=$(B)/user/lib/%.o) $(ULIB) user/user.ld | $(TOOLDEP)
	$(TLD) -T user/user.ld -z max-page-size=4096 -o $@ $(UCORE:%=$(B)/user/lib/%.o) $(VPNOBJ:%=$(B)/user/vpn/%.o) $(B)/user/lib/tlsfull.o $(B)/user/lib/pksign.o $(ULIB)
$(B)/user/vpn/%.o: user/vpn/%.c user/vpn/vpn.h user/lib/net.h user/lib/mk.h include/mk/*.h $(TOOLDEP)
	@mkdir -p $(@D)
	$(TCC) $(UCFLAGS) -Os -c $< -o $@
$(B)/user/lib/tlsfull.o: user/lib/tls.c
$(B)/user/lib/pksign.o: lib/pubkey.c
# Mail (user/mail): the protocols (mail.c) and the message decoding (mime.c).
$(B)/mail.elf: $(B)/user/mail/mail.o $(B)/user/mail/mime.o $(UCORE:%=$(B)/user/lib/%.o) $(ULIB) user/user.ld | $(TOOLDEP)
	$(TLD) -T user/user.ld -z max-page-size=4096 -o $@ $(UCORE:%=$(B)/user/lib/%.o) $(B)/user/mail/mail.o $(B)/user/mail/mime.o $(ULIB)
$(B)/user/mail/%.o: user/mail/%.c user/mail/mail.h user/lib/net.h user/lib/mk.h include/mk/*.h $(TOOLDEP)
	@mkdir -p $(@D)
	$(TCC) $(UCFLAGS) -c $< -o $@

# The USB server (user/usb): the xHCI controller, hubs, disks, keyboards and mice.
USBSRV  := usb xhci pci msc hid btusb uvc kbl
$(B)/usb.elf: $(USBSRV:%=$(B)/user/usb/%.o) $(UCORE:%=$(B)/user/lib/%.o) $(ULIB) user/user.ld | $(TOOLDEP)
	$(TLD) -T user/user.ld -z max-page-size=4096 -o $@ $(UCORE:%=$(B)/user/lib/%.o) $(USBSRV:%=$(B)/user/usb/%.o) $(ULIB)
$(B)/user/usb/%.o: user/usb/%.c user/usb/usb.h user/lib/hidrep.h user/lib/mk.h include/mk/*.h $(TOOLDEP)
	@mkdir -p $(@D)
	$(TCC) $(UCFLAGS) -c $< -o $@

# The desktop has several files; its font is drawn in tools/mkfont.py, its logo in tools/mklogo.py.
ATLAS   := atlas panel edit setup draw font font15 font18 font13 fontsans sans screen igfx wm settings files icons pins repo mail cam inst client logo card
$(B)/atlas.elf: $(ATLAS:%=$(B)/user/atlas/%.o) $(UCORE:%=$(B)/user/lib/%.o) $(ULIB) user/user.ld | $(TOOLDEP)
	$(TLD) -T user/user.ld -z max-page-size=4096 -o $@ $(UCORE:%=$(B)/user/lib/%.o) $(ATLAS:%=$(B)/user/atlas/%.o) $(ULIB)
$(B)/user/atlas/igfx.o: user/lib/eld.h
$(B)/user/atlas/draw.o $(B)/user/atlas/fontsans.o $(B)/user/atlas/sans.o: user/atlas/fontsans.h
$(B)/user/audiod.o: user/audiod/codec.c user/audiod/pi.c user/lib/eld.h user/lib/mbox.h
$(B)/user/atlas/%.o: user/atlas/%.c user/atlas/draw.h user/atlas/atlas.h user/lib/mk.h include/mk/*.h $(TOOLDEP)
	@mkdir -p $(@D)
	$(TCC) $(UCFLAGS) -c $< -o $@
$(B)/user/atlas/icons.o: UCFLAGS := $(filter-out -mgeneral-regs-only,$(UCFLAGS)) -Os   # (shapes: it computes with fractions; each drawn once)
$(foreach f,setup inst cam repo pins settings mail files,$(B)/user/atlas/$(f).o): UCFLAGS += -Os   # (screens with little to draw: small, not fast)
$(B)/user/atlas/igfx.o: UCFLAGS += -Os      # (runs once, its time the hardware's waits: small, not fast)
user/atlas/font.c: tools/mkfont.py
	python3 tools/mkfont.py $@

# git (user/git, docs/git.md): several files.
GIT     := git odb diff proto
$(B)/git.elf: $(GIT:%=$(B)/user/git/%.o) $(UCORE:%=$(B)/user/lib/%.o) $(ULIB) user/user.ld | $(TOOLDEP)
	$(TLD) -T user/user.ld -z max-page-size=4096 -o $@ $(UCORE:%=$(B)/user/lib/%.o) $(GIT:%=$(B)/user/git/%.o) $(ULIB)
$(B)/user/git/%.o: user/git/%.c user/git/git.h user/lib/mk.h user/lib/net.h include/mk/*.h $(TOOLDEP)
	@mkdir -p $(@D)
	$(TCC) $(UCFLAGS) -c $< -o $@

# ---- sicc on SIEOS: /bin/cc (docs/cc.md, "sicc on SIEOS"): the compiler as a
# SIEOS program, with the C library it needs (cc/libc: sieos.c on SIEOS's
# library, fmt.c for formatting and exact number parsing); /lib/sicc holds
# what programs are built with (headers, start, library, linker script).
CC_CF   := $(filter-out -mgeneral-regs-only -Wall -Wextra,$(UCFLAGS)) -w -DSICC_SIEOS -Icc
SICC_LIB := $(UCORE:%=$(B)/user/lib/%.o) $(ULIB) $(B)/user/cc/rt.o user/user.ld
# (the compiler's runtime: sicc's rt.c; gcc's code on x86-64 also wants libgcc's)
CC_RT   := $(B)/user/cc/rt.o $(if $(filter x86_64,$(ARCH)),$(shell gcc -print-libgcc-file-name))
$(B)/cc.elf: $(SICC_SRC:%=$(B)/user/cc/%.o) $(B)/user/cc/libc-sieos.o $(B)/user/cc/libc-fmt.o $(B)/user/cc/rt.o $(UCORE:%=$(B)/user/lib/%.o) $(ULIB) user/user.ld | $(TOOLDEP)
	$(TLD) -T user/user.ld -z max-page-size=4096 -o $@ $(UCORE:%=$(B)/user/lib/%.o) $(SICC_SRC:%=$(B)/user/cc/%.o) $(B)/user/cc/libc-sieos.o $(B)/user/cc/libc-fmt.o $(ULIB) $(CC_RT)
$(B)/user/cc/rt.o: cc/rt/rt.c $(TOOLDEP)
	@mkdir -p $(@D)
	$(TCC) $(CC_CF) -c $< -o $@
$(B)/user/cc/%.o: cc/%.c cc/*.inc cc/sicc.h cc/ir.h cc/sys.h $(TOOLDEP)
	@mkdir -p $(@D)
	$(TCC) $(CC_CF) $(if $(filter main,$*),-Dmain=sicc_main) -c $< -o $@
$(B)/user/cc/libc-%.o: cc/libc/%.c user/lib/mk.h $(TOOLDEP)
	@mkdir -p $(@D)
	$(TCC) $(CC_CF) -DFMT_NO_STDOUT -c $< -o $@

# ---- sia, the assistant (user/sia, docs/ai-plan.md): siad, the server,
# is siad.c + its backends + our language-model engine (llm/); sia, the
# command, is an ordinary program. The engine computes in floating point
# and AVX2 (chosen at run time from what the CPU has), so these files are
# built without -mgeneral-regs-only. remote.c, the backend for a remote
# model (it needs the network), is linked when present, a stub otherwise.
SIA_REMOTE := $(if $(wildcard user/sia/remote.c),remote,remote_stub)
SIAD    := siad memory local $(SIA_REMOTE)
LLM_SIEOS := gguf quant model tok chat math $(if $(filter arm64,$(ARCH)),neon neon_dot)
# (AArch64: the NEON kernels, twice: plain, and with sdot for the CPUs that have it)
$(B)/user/llm/neon_dot.o: SIA_CF += -march=armv8.2-a+dotprod
SIA_CF  := $(filter-out -mgeneral-regs-only,$(UCFLAGS)) -fno-math-errno
$(B)/siad.elf: $(SIAD:%=$(B)/user/sia/%.o) $(LLM_SIEOS:%=$(B)/user/llm/%.o) $(UCORE:%=$(B)/user/lib/%.o) $(ULIB) user/user.ld | $(TOOLDEP)
	$(TLD) -T user/user.ld -z max-page-size=4096 -o $@ $(UCORE:%=$(B)/user/lib/%.o) $(SIAD:%=$(B)/user/sia/%.o) $(LLM_SIEOS:%=$(B)/user/llm/%.o) $(ULIB)
$(B)/user/sia/%.o: user/sia/%.c user/sia/backend.h llm/llm.h user/lib/mk.h include/mk/*.h $(TOOLDEP)
	@mkdir -p $(@D)
	$(TCC) $(SIA_CF) -c $< -o $@
$(B)/user/llm/%.o: llm/%.c llm/llm.h llm/internal.h $(TOOLDEP)
	@mkdir -p $(@D)
	$(TCC) $(SIA_CF) -c $< -o $@

# Programs that compute in floating point or vector registers: built
# without -mgeneral-regs-only (the kernel saves those registers per
# thread, kernel/arch/x86_64/fpu.c; the servers keep the flag and never pay for it).
FPU_PROGS := ktest
$(FPU_PROGS:%=$(B)/user/%.o): UCFLAGS := $(filter-out -mgeneral-regs-only,$(UCFLAGS))

# ---- /bin/python: MicroPython, fetched and built by its own rules (also an FPU program)
include user/python/python.mk
include user/posix/posix.mk
include user/web/deps.mk
include user/web/jsc.mk
include user/web/webkit.mk
include user/scriptures/scriptures.mk
include user/lib/ui/ui.mk

# ---- the disk: a SieFS image of rootfs/ plus the programs in /bin.
# build/rootfs is the staging copy. The image is made once (mkfs.siefs);
# after that, when rootfs/ or a program changes, only those files are
# copied into it (host tool "siefs put"), so what you wrote on the disk
# while SIEOS ran stays. "make newdisk" starts again from scratch.
# DISK: the size of a new disk (sparse: only what is written takes space);
# TESTDISK: the tests' fresh disks.
DISK    ?= 3G
TESTDISK ?= 64M
ROOTFS  := $(shell find rootfs -type f)
# SIEOS's own programs that SIEOS builds itself (make + cc): their sources
# in /src/sieos, next to its Makefile (rootfs/src/sieos, docs/make.md)
SELF_SRC := $(foreach p,hello sh make,user/$(p)/$(p).c)
MANPAGES := $(wildcard man/*/*.[0-9])
$(B)/rootfs.stamp: $(ROOTFS) $(SELF_SRC) $(MANPAGES) tools/man.py $(BINS:%=$(B)/%.elf) $(if $(filter atlas,$(KARCH_NOBINS)),$(B)/noscreen.elf) $(SICC_LIB)
	rm -rf $(B)/rootfs && mkdir -p $(B)/rootfs && cp -R rootfs/. $(B)/rootfs/ && cp $(SELF_SRC) $(B)/rootfs/src/sieos/
	mkdir -p $(B)/rootfs/bin $(B)/rootfs/home $(B)/rootfs/tmp
	mkdir -p $(B)/rootfs/lib/sicc/include/mk && cp cc/include/*.h user/lib/mk.h user/lib/gpio.h siefs/siefs.h $(B)/rootfs/lib/sicc/include/ && \
	    cp include/mk/*.h $(B)/rootfs/lib/sicc/include/mk/ && cp $(SICC_LIB) $(B)/rootfs/lib/sicc/
	for p in $(BINS); do cp $(B)/$$p.elf $(B)/rootfs/bin/$$p; done
	python3 tools/man.py install man $(B)/rootfs/usr/share/man
	mkdir -p $(B)/rootfs/lib/fonts
	$(if $(filter atlas,$(KARCH_NOBINS)),cp $(B)/noscreen.elf $(B)/rootfs/bin/atlas)
	for l in $(LINKS); do ln -s $${l%/*} $(B)/rootfs/bin/$${l#*/}; done
	chmod -R u=rwX,go=rX $(B)/rootfs && chmod 755 $(B)/rootfs/bin/* && chmod 1777 $(B)/rootfs/tmp
	touch $@
# The disk is changed by the host tools: never while a QEMU has it (they
# lock it as QEMU does: both writing would damage it, tools/hostdir.c).
DISK_ALONE = $(B)/host/siefs $(B)/disk.img df >/dev/null || { echo "make: $(B)/disk.img left as it is: stop the QEMU running on it, then make again"; exit 1; }
$(B)/disk.img: $(B)/rootfs.stamp $(B)/host/mkfs.siefs $(B)/host/siefs $(PKGFILES)
	@if [ ! -f $@ ]; then \
	    echo "mkfs.siefs: new disk $@ ($(DISK))"; \
	    $(B)/host/mkfs.siefs -s $(DISK) -L SIEOS -d $(B)/rootfs $@ $(if $(PKGS),&& $(PKG) install $(B)/host/siefs $@ $(PKGFILES)); \
	else \
	    $(DISK_ALONE); \
	    echo "updating $@ with the changed files of $(B)/rootfs"; \
	    cd $(B)/rootfs && for d in $$(find . -mindepth 1 -type d); do ../host/siefs ../disk.img mkdir /$${d#./} 2>/dev/null; done; \
	    for f in $$(find . -type f -newer ../disk.img); do \
	        ../host/siefs ../disk.img put $$f /$${f#./} || exit 1; \
	        case $$f in ./bin/*) ../host/siefs ../disk.img chmod 755 /$${f#./};; esac; done; \
	    for l in $(LINKS); do ../host/siefs ../disk.img symlink $${l%/*} /bin/$${l#*/} 2>/dev/null; done; \
	    cd ../.. && touch $@; \
	fi
# The default model for sia (models/, docs/llm.md), the same on every image, goes
# in /models once (386 MB: copied only if missing, and not if the package model-large,
# which replaces it, is installed). MODEL= picks another file of models/.
MODEL   ?= smollm2-360m-instruct-q8_0.gguf
model: $(B)/disk.img
	@if [ ! -f models/$(MODEL) ]; then echo "model: models/$(MODEL) is missing (docs/llm.md says where to get it)"; \
	elif ! { $(DISK_ALONE); $(B)/host/siefs $(B)/disk.img stat /models/$(MODEL) >/dev/null 2>&1 || \
	         $(B)/host/siefs $(B)/disk.img stat /etc/pkg/model-large >/dev/null 2>&1; }; then \
	    free=$$($(B)/host/siefs $(B)/disk.img df 2>&1 | sed -n 's/.*KiB, \([0-9]*\) free,.*/\1/p'); \
	    if [ $$(( $${free:-0} * 4096 )) -lt $$(( $$(wc -c < models/$(MODEL)) + 16777216 )) ]; then \
	        echo "model: $(B)/disk.img is too small for models/$(MODEL) (it was made with an older, smaller DISK size)."; \
	        echo "       'make newdisk' makes a $(DISK) one (what you wrote on the old one is lost); sia says 'no model' until then."; \
	    else echo "copying models/$(MODEL) into /models on $(B)/disk.img"; \
	        $(B)/host/siefs $(B)/disk.img mkdir /models 2>/dev/null; \
	        $(B)/host/siefs $(B)/disk.img put models/$(MODEL) /models/$(MODEL); fi; fi
newdisk:
	rm -f $(B)/disk.img
	$(MAKE) PKGS="$(PKGS)" $(B)/disk.img

# ---- running. QEMU loads the kernel and the programs itself (multiboot):
# each -initrd entry is a program file; the first is init, the supervisor, which
# starts the others (and starts them again if they fail). KVM when available.
SMP     ?= 4
# MEM: the assistant's model needs ~1.5 GiB (QEMU only takes what is used).
MEM     ?= 4G
ACCEL   := $(shell [ -w /dev/kvm ] && echo "-accel kvm -cpu host")
QEMU_x86_64 := qemu-system-x86_64 -smp $(SMP) -m $(MEM) $(ACCEL) -no-reboot -kernel $(B)/kernel.bin \
           -initrd "$(B)/init.elf,$(B)/con.elf,$(B)/usb.elf,$(B)/vblk.elf,$(B)/fs.elf" \
           -drive file=$(B)/disk.img,if=none,id=d0,format=raw \
           -device virtio-blk-pci,drive=d0,disable-modern=on \
           -netdev user,id=n0 -device virtio-net-pci,netdev=n0,disable-modern=on,addr=5
# arm64 (QEMU's "virt" machine, with the Pis' interrupt controller, GICv2, and the
# Pi 4's processor, Cortex-A72): no KVM here, so QEMU emulates the processors
# (one host thread each). The kernel is an "Image", the boot modules one
# archive (-initrd), the disk and network card virtio over MMIO.
QEMU_A64SYS ?= $(shell command -v qemu-system-aarch64 || echo $(CURDIR)/.hosttools/usr/bin/qemu-system-aarch64)
# CPU64: the emulated ARM processor: cortex-a72 = the Pi 4's (no dot product);
# max (or cortex-a76) = like the Pi 5's, with dot product
CPU64 ?= cortex-a72
QEMU_arm64 := $(QEMU_A64SYS) -M virt,gic-version=2 -cpu $(CPU64) -smp $(SMP) -m $(MEM) \
           -accel tcg,thread=multi -no-reboot -kernel $(B)/kernel.bin -initrd $(B)/modules.img \
           -drive file=$(B)/disk.img,if=none,id=d0,format=raw -device virtio-blk-device,drive=d0 \
           -netdev user,id=n0 -device virtio-net-device,netdev=n0
QEMU    := $(QEMU_$(ARCH))
# The screen and its keyboard and pointer, for run and gui-test (the other
# tests run without a screen): x86 has its VGA, PS/2 keyboard and mouse;
# arm64 (virt) gets QEMU's ramfb and virtio keyboard and tablet.
SCREEN_arm64 := -device ramfb -device virtio-keyboard-device -device virtio-tablet-device
SCREEN  := $(SCREEN_$(ARCH))
# arm64: the boot modules in one archive of our own (tools/mkmods.py), init first
$(B)/modules.img: $(PROGS:%=$(B)/%.elf) tools/mkmods.py
	python3 tools/mkmods.py $@ $(B)/init.elf $(B)/con.elf $(B)/usb.elf $(B)/vblk.elf $(B)/fs.elf
SERIAL  := -chardev stdio,id=s0,signal=off -serial chardev:s0
# The QEMU window: resizable; the picture is scaled to the window size.
WINDOW  ?= gtk,zoom-to-fit=on

# GPU3D=1: a card with 3D, drawn by the PC's own, has the screen (docs/gl.md; needs the package gl:
# PKGS=gl). x86: it is a VGA card too, for a system without the package; arm64: ramfb is then in the
# window's View menu.
GPU3D   ?=
CARD3D_x86_64 := -vga none -device virtio-vga-gl
CARD3D_arm64  := -device virtio-gpu-gl-pci
CARD3D   = $(if $(GPU3D),$(CARD3D_$(ARCH)))
# SOUND: a sound card, heard on this computer: the host's sound system that
# runs (pipewire or pa; else alsa); SOUND= for none, or another of "qemu -audiodev help".
# (Only here: the tests have their own, or none.)
QEMU_AUDIO = $(shell $(firstword $(QEMU)) -audiodev help 2>/dev/null)
SOUND   ?= $(firstword $(foreach s,pipewire:pipewire-0 pa:pulse/native,$(if $(filter $(word 1,$(subst :, ,$(s))),$(QEMU_AUDIO)),$(if $(wildcard $(XDG_RUNTIME_DIR)/$(word 2,$(subst :, ,$(s)))),$(word 1,$(subst :, ,$(s)))))) $(filter alsa,$(QEMU_AUDIO)))
# use-timer=off: the sound goes at the host's pace; by QEMU's own timer, 43 ms were lost each time drawing its window made that late.
SOUNDCARD = $(if $(SOUND),-audiodev $(SOUND)$(,)id=snd -device intel-hda -device hda-duplex$(,)audiodev=snd$(,)use-timer=off)
run: all model
	$(QEMU) $(CARD3D) $(SCREEN) $(SOUNDCARD) -display $(WINDOW)$(if $(GPU3D),$(,)gl=on) $(SERIAL)
# run-nox: no screen at all (no display card): the first start happens on this terminal
run-nox: all model
	$(QEMU) -display none -vga none $(SERIAL)
# The test starts from a fresh disk (no accounts: it runs the first-start
# setup), never from yours.
test: all $(B)/host/fsck.siefs man-check
	rm -f $(B)/test.img && $(B)/host/mkfs.siefs -s $(TESTDISK) -L SIEOS -d $(B)/rootfs $(B)/test.img >/dev/null
	python3 tools/boottest.py $(SMP) $(B)/host $(B)/test.img $(subst $(B)/disk.img,$(B)/test.img,$(QEMU)) -display none -vga none -serial stdio
	python3 tools/crashtest.py $(SMP) $(B)/host $(B)/test.img $(subst $(B)/disk.img,$(B)/test.img,$(QEMU)) -display none -vga none -serial stdio
# man-check: every program and system call has a page, every option a page shows is in its
# program's source; man-html: the manual as web pages (build/man-html/index.html)
man-check:
	@python3 tools/man.py check man include/mk/abi.h $(BINS) $(PROGS) $(notdir $(LINKS))
man-html:
	python3 tools/man.py html man build/man-html
.PHONY: man-check man-html
# gui-test: the desktop, through QEMU's control socket (screenshots in build/screens)
gui-test: all $(B)/host/fsck.siefs
	rm -f $(B)/test.img && $(B)/host/mkfs.siefs -s $(TESTDISK) -L SIEOS -d $(B)/rootfs $(B)/test.img >/dev/null
	python3 tools/guitest.py $(SMP) $(B)/screens $(B)/test.img $(subst $(B)/disk.img,$(B)/test.img,$(QEMU)) $(SCREEN) -display none -serial stdio
# gui-test-real: the same, but the assistant panel talks to the real sia with the
# default model copied onto the test disk (slower; needs models/$(MODEL))
gui-test-real: all $(B)/host/fsck.siefs
	rm -f $(B)/test.img && $(B)/host/mkfs.siefs -s 3G -L SIEOS -d $(B)/rootfs $(B)/test.img >/dev/null
	$(B)/host/siefs $(B)/test.img mkdir /models && $(B)/host/siefs $(B)/test.img put models/$(MODEL) /models/$(MODEL)
	SIA_REAL=1 python3 tools/guitest.py $(SMP) $(B)/screens $(B)/test.img $(subst $(B)/disk.img,$(B)/test.img,$(QEMU)) $(SCREEN) -display none -serial stdio
# crash-test: only the crash-recovery part (kills servers while they work)
crash-test: all $(B)/host/fsck.siefs
	rm -f $(B)/test.img && $(B)/host/mkfs.siefs -s $(TESTDISK) -L SIEOS -d $(B)/rootfs $(B)/test.img >/dev/null
	python3 tools/crashtest.py $(SMP) $(B)/host $(B)/test.img $(subst $(B)/disk.img,$(B)/test.img,$(QEMU)) -display none -vga none -serial stdio
# power-test (x86-64): ACPI in QEMU (tools/powertest.py, user/acpid): suspend to RAM and
# waking up (three times: by the monitor, again while fsloop works, by the clock: `suspend 3`), the network and files after; reboot; the power button
power-test: all $(B)/host/fsck.siefs
	rm -f $(B)/test.img && $(B)/host/mkfs.siefs -s $(TESTDISK) -L SIEOS -d $(B)/rootfs $(B)/test.img >/dev/null
	python3 tools/powertest.py $(SMP) $(B)/test.img $(subst $(B)/disk.img,$(B)/test.img,$(QEMU)) -display none -vga none -serial stdio
# kernel-test: floating-point and AVX registers per thread, thread-local
# variables (in programs built by gcc and by sicc), memory quotas (tools/ktest.py);
# then booted again with pcores=SMP/2 (half the CPUs pretend to be E-cores): placement

$(B)/ktest-sicc.elf: user/ktest/ktest.c $(B)/host/sicc $(TOOLDEP) $(UCORE:%=$(B)/user/lib/%.o) $(ULIB) user/user.ld
	$(KTEST_CC) $(filter-out -mgeneral-regs-only,$(UCFLAGS)) -c $< -o $(B)/user/ktest-sicc.o
	$(TLD) -T user/user.ld -z max-page-size=4096 -o $@ $(UCORE:%=$(B)/user/lib/%.o) $(B)/user/ktest-sicc.o $(ULIB)
kernel-test: all $(B)/ktest-sicc.elf
	rm -f $(B)/test.img && $(B)/host/mkfs.siefs -s $(TESTDISK) -L SIEOS -d $(B)/rootfs $(B)/test.img >/dev/null
	$(B)/host/siefs $(B)/test.img put $(B)/ktest-sicc.elf /bin/ktest-sicc && $(B)/host/siefs $(B)/test.img chmod 755 /bin/ktest-sicc
	python3 tools/ktest.py kernel $(SMP) $(B)/test.img $(subst $(B)/disk.img,$(B)/test.img,$(QEMU)) -display none -vga none -serial stdio
	python3 tools/ktest.py place $(SMP) $(B)/test.img $(subst $(B)/disk.img,$(B)/test.img,$(QEMU)) -display none -vga none -serial stdio -append pcores=$$(( $(SMP) / 2 ))
# sig-test: signals (tools/sigtest.py): the kernel's part (ktest sig, by gcc and sicc),
# Ctrl-C on the console (busy, sleeping, reading, on the network; a handler), kill, Python
sig-test: all $(B)/ktest-sicc.elf
	rm -f $(B)/test.img && $(B)/host/mkfs.siefs -s $(TESTDISK) -L SIEOS -d $(B)/rootfs $(B)/test.img >/dev/null
	$(PKG) install $(B)/host/siefs $(B)/test.img $(PKGDIR)/python.pkg
	$(B)/host/siefs $(B)/test.img put $(B)/ktest-sicc.elf /bin/ktest-sicc && $(B)/host/siefs $(B)/test.img chmod 755 /bin/ktest-sicc
	python3 tools/sigtest.py $(SMP) $(B)/test.img $(subst $(B)/disk.img,$(B)/test.img,$(QEMU)) -display none -vga none -serial stdio
# ipc-bench: the IPC round trip and 40 clients calling one server (SMP=1, 4, 8, 16...)
ipc-bench: all
	rm -f $(B)/test.img && $(B)/host/mkfs.siefs -s $(TESTDISK) -L SIEOS -d $(B)/rootfs $(B)/test.img >/dev/null
	python3 tools/ktest.py bench $(SMP) $(B)/test.img $(subst $(B)/disk.img,$(B)/test.img,$(QEMU)) -display none -vga none -serial stdio
# sia-test: the assistant on a fresh disk with a small model (fast):
# answers, two conversations at once, siad killed during an answer
# (init restarts it), speed and memory. SIATEST_MODEL= another one of models/.
SIATEST_MODEL ?= SmolLM2-135M-Instruct-Q8_0.gguf
sia-test: all
	rm -f $(B)/test.img && $(B)/host/mkfs.siefs -s 2G -L SIEOS -d $(B)/rootfs $(B)/test.img >/dev/null
	$(B)/host/siefs $(B)/test.img mkdir /models && $(B)/host/siefs $(B)/test.img put models/$(SIATEST_MODEL) /models/$(SIATEST_MODEL)
	printf 'backend=local\nmodel=/models/%s\n' $(SIATEST_MODEL) > $(B)/sia-test.conf && $(B)/host/siefs $(B)/test.img put $(B)/sia-test.conf /etc/sia.conf
	python3 tools/ktest.py sia $(SMP) $(B)/test.img $(subst $(B)/disk.img,$(B)/test.img,$(QEMU)) -display none -vga none -serial stdio
# sia-mem-test: sia's memory (docs/sia.md): conversations saved and continued
# after a restart, an idle stop and a reboot; compaction; facts; privacy
sia-mem-test: all
	rm -f $(B)/test.img && $(B)/host/mkfs.siefs -s 2G -L SIEOS -d $(B)/rootfs $(B)/test.img >/dev/null
	$(B)/host/siefs $(B)/test.img mkdir /models && $(B)/host/siefs $(B)/test.img put models/$(SIATEST_MODEL) /models/$(SIATEST_MODEL)
	printf 'backend=local\nmodel=/models/%s\n' $(SIATEST_MODEL) > $(B)/sia-test.conf && $(B)/host/siefs $(B)/test.img put $(B)/sia-test.conf /etc/sia.conf
	python3 tools/siamemtest.py $(SMP) $(B)/test.img $(subst $(B)/disk.img,$(B)/test.img,$(QEMU)) -display none -vga none -serial stdio
# demand-test: servers started on demand (the network, the assistant), stopped
# when unused and started again; calls racing a stop (tools/demandtest.py)
# cc-sieos-test: sicc on SIEOS (/bin/cc) compiles tests/cc/sieos/*.c there, and they run
# gfxhat's text part (the console's log on a GFX HAT), on this machine
gfxhat-test:
	tests/gfxhat/run.sh

# gpio-test: the GPIO server, its library and /bin/gpio (simulated pins on QEMU)
gpio-test: all
	rm -f $(B)/test.img && $(B)/host/mkfs.siefs -s 128M -L SIEOS -d $(B)/rootfs $(B)/test.img >/dev/null
	$(B)/host/siefs $(B)/test.img mkdir /tmp/t && $(B)/host/siefs $(B)/test.img chmod 777 /tmp/t
	for f in tests/gpio/*.c; do $(B)/host/siefs $(B)/test.img put $$f /tmp/t/$$(basename $$f) || exit 1; done
	python3 tools/gpiotest.py $(SMP) $(B)/test.img $(subst $(B)/disk.img,$(B)/test.img,$(QEMU)) -display none -vga none -serial stdio
cc-sieos-test: all
	rm -f $(B)/test.img && $(B)/host/mkfs.siefs -s 128M -L SIEOS -d $(B)/rootfs $(B)/test.img >/dev/null
	$(B)/host/siefs $(B)/test.img mkdir /tmp/t && $(B)/host/siefs $(B)/test.img chmod 777 /tmp/t
	for f in tests/cc/sieos/*.c; do $(B)/host/siefs $(B)/test.img put $$f /tmp/t/$$(basename $$f) || exit 1; done
	python3 tools/cctest.py $(SMP) $(B)/test.img $(subst $(B)/disk.img,$(B)/test.img,$(QEMU)) -display none -vga none -serial stdio
# make-test: make on SIEOS (/bin/make, docs/make.md) builds /src/hello-make and
# SIEOS's own hello, sh and make with /bin/cc there (tools/maketest.py)
make-test: all
	rm -f $(B)/test.img && $(B)/host/mkfs.siefs -s 128M -L SIEOS -d $(B)/rootfs $(B)/test.img >/dev/null
	$(B)/host/siefs $(B)/test.img mkdir /tmp/t && $(B)/host/siefs $(B)/test.img chmod 777 /tmp/t
	$(B)/host/siefs $(B)/test.img put tests/make/fail.mk /tmp/t/fail.mk
	python3 tools/maketest.py $(SMP) $(B)/test.img $(subst $(B)/disk.img,$(B)/test.img,$(QEMU)) -display none -vga none -serial stdio
# py-test: /bin/python (MicroPython, docs/python.md): its package installed by /bin/pkg (from the
# host's web server, from a file; removed), then scripts, files, modules, the prompt, sockets
py-test: all
	rm -f $(B)/test.img && $(B)/host/mkfs.siefs -s 128M -L SIEOS -d $(B)/rootfs $(B)/test.img >/dev/null
	$(B)/host/siefs $(B)/test.img mkdir /tmp/t && $(B)/host/siefs $(B)/test.img chmod 777 /tmp/t
	for f in tests/python/*.py $(PKGDIR)/python.pkg; do $(B)/host/siefs $(B)/test.img put $$f /tmp/t/$$(basename $$f) || exit 1; done
	python3 tools/pythontest.py $(SMP) $(B)/test.img $(PKGDIR)/python.pkg $(subst $(B)/disk.img,$(B)/test.img,$(QEMU)) -display none -vga none -serial stdio
# git-test: /bin/git against the host's git (git daemon, git http-backend):
# clone, commit, push, pull, merge; SIEOS's repositories checked by git fsck (tools/gittest.py)
git-test: all
	rm -f $(B)/test.img && $(B)/host/mkfs.siefs -s 128M -L SIEOS -d $(B)/rootfs $(B)/test.img >/dev/null
	$(B)/host/siefs $(B)/test.img mkdir /tmp/t && $(B)/host/siefs $(B)/test.img chmod 777 /tmp/t
	python3 tools/gittest.py $(SMP) $(B)/host $(B)/test.img $(subst $(B)/disk.img,$(B)/test.img,$(QEMU)) -display none -vga none -serial stdio
# audio-test: sound (docs/audio.md) on QEMU's intel-hda + hda-duplex, output to a WAV file:
# vol, play (the tone checked in QEMU's file), mute, rec (tools/audiotest.py); first the HDMI codec test (hdmi-test)
audio-test: all hdmi-test igfx-test
	rm -f $(B)/test.img && $(B)/host/mkfs.siefs -s 128M -L SIEOS -d $(B)/rootfs $(B)/test.img >/dev/null
	$(B)/host/siefs $(B)/test.img mkdir /tmp/t && $(B)/host/siefs $(B)/test.img chmod 777 /tmp/t
	python3 tools/audiotest.py $(SMP) $(B)/host $(B)/test.img $(subst $(B)/disk.img,$(B)/test.img,$(QEMU)) -display none -vga none -serial stdio
demand-test: all
	rm -f $(B)/test.img && $(B)/host/mkfs.siefs -s 1G -L SIEOS -d $(B)/rootfs $(B)/test.img >/dev/null
	$(B)/host/siefs $(B)/test.img mkdir /models && $(B)/host/siefs $(B)/test.img put models/$(SIATEST_MODEL) /models/$(SIATEST_MODEL)
	printf 'backend=local\nmodel=/models/%s\n' $(SIATEST_MODEL) > $(B)/sia-test.conf && $(B)/host/siefs $(B)/test.img put $(B)/sia-test.conf /etc/sia.conf
	python3 tools/demandtest.py $(SMP) $(B)/test.img $(subst $(B)/disk.img,$(B)/test.img,$(QEMU)) -display none -vga none -serial stdio
# clean keeps the disk image (your files in SIEOS); distclean removes it too.
clean:
	find $(B) -mindepth 1 -maxdepth 1 ! -name disk.img -exec rm -rf {} + 2>/dev/null || true
distclean:
	rm -rf $(B)

.PHONY: all run run-nox test crash-test power-test audio-test gpio-test gui-test gui-test-real kernel-test sig-test ipc-bench gfxhat-test sia-test sia-mem-test demand-test make-test py-test git-test model clean distclean newdisk FORCE
.SECONDARY:

# ---- The Raspberry Pis (ARCH=arm64, docs/raspberrypi.md). PI=4 or 5.
#   make ARCH=arm64 PI=4 sdcard [PKGS=model]    an SD card image, build-arm64/sieos-pi4.img
#                                                and the same compressed, .img.xz (IMGXZ=: not)
#   make ARCH=arm64 run-pi4                      QEMU's Raspberry Pi 4 (raspi4b) with that kind of card
#   make ARCH=arm64 pi4-test                     the boot and crash tests on QEMU's raspi4b
#   make ARCH=arm64 pi4-sdbench / sdhci-bench    SD card speed (raspi4b; virt with a PCI SD controller: DMA)
# The boards' device trees come from the Raspberry Pi firmware (not part of
# SIEOS): fetched once into .hosttools/rpi/ for QEMU. The firmware files a
# real card needs (the Pi 4's start4.elf, fixup4.dat, device tree and overlay;
# the Pi 5's device tree) are fetched once too, into .hosttools/rpi/boot/, at a
# pinned commit of the firmware repository; FIRMWARE=dir takes them from dir.
PI      ?= 4
# SDDISK: the SieFS partition's size on the card image: small (1 GiB with
# the packages, 256 MiB without), SIEOS extends it to the card's end on the first start;
# SDDISK=7G makes a full-size image as before.
# IMGXZ: the key's and the cards' images are compressed too, NAME.img.xz beside
# NAME.img (xz, every CPU; writers like balenaEtcher take it as is). IMGXZ=: not.
IMGXZ   ?= 1
XZIMG    = $(if $(IMGXZ),xz -T0 -kf $(1) && du -m $(1).xz,rm -f $(1).xz)
SDDISK  ?= $(if $(filter model web,$(PKGS)),1G,256M)
.hosttools/rpi/%.dtb:
	mkdir -p $(@D) && curl -sfL -o $@ https://raw.githubusercontent.com/raspberrypi/firmware/master/boot/$*.dtb
# The Wi-Fi chip's firmware (not part of SIEOS: the Raspberry Pi's, under its
# own licence), fetched once like the device trees, at a pinned commit of the
# RPi-Distro firmware-nonfree repository, and copied onto the card by sdcard.
# The .bin is Cypress's "standard" build (it has the internal supplicant, for
# WPA2); the nvram .txt and the .clm_blob are the Pi's.
BRCMFW  := https://raw.githubusercontent.com/RPi-Distro/firmware-nonfree/c91cd2804cf7463aab913e7247c176049f16bbd6/debian/config/brcm80211
WIFIFW  := .hosttools/rpi/fw/brcmfmac43455-sdio.bin .hosttools/rpi/fw/brcmfmac43455-sdio.clm_blob .hosttools/rpi/fw/brcmfmac43455-sdio.txt
.hosttools/rpi/fw/brcmfmac43455-sdio.bin:
	mkdir -p $(@D) && curl -sfL -o $@ $(BRCMFW)/cypress/cyfmac43455-sdio-standard.bin
.hosttools/rpi/fw/brcmfmac43455-sdio.clm_blob:
	mkdir -p $(@D) && curl -sfL -o $@ $(BRCMFW)/cypress/cyfmac43455-sdio.clm_blob
.hosttools/rpi/fw/brcmfmac43455-sdio.txt:
	mkdir -p $(@D) && curl -sfL -o $@ $(BRCMFW)/brcm/brcmfmac43455-sdio.txt
RPIFWURL := https://raw.githubusercontent.com/raspberrypi/firmware/cceff4554e21713dd387b9bf3840e3b967fdbdd9/boot
RPIFW    := $(addprefix .hosttools/rpi/boot/,start4.elf fixup4.dat bcm2711-rpi-4-b.dtb bcm2712-rpi-5-b.dtb overlays/disable-bt.dtbo)
FIRMWARE ?= .hosttools/rpi/boot
.hosttools/rpi/boot/%:
	mkdir -p $(@D) && curl -sfL -o $@.tmp $(RPIFWURL)/$* && mv $@.tmp $@
sdcard: all $(WIFIFW) $(if $(filter .hosttools/rpi/boot,$(FIRMWARE)),$(RPIFW)) .hosttools/bt/BCM4345C0.hcd $(PKGFILES)
	rm -f $(B)/sd-siefs.img && $(B)/host/mkfs.siefs -s $(SDDISK) -L SIEOS -d $(B)/rootfs $(B)/sd-siefs.img
	$(if $(PKGS),$(PKG) install $(B)/host/siefs $(B)/sd-siefs.img $(PKGFILES))
	$(B)/host/siefs $(B)/sd-siefs.img mkdir /lib/firmware 2>/dev/null; $(B)/host/siefs $(B)/sd-siefs.img mkdir /lib/firmware/brcm 2>/dev/null; \
	    for f in $(WIFIFW) .hosttools/bt/BCM4345C0.hcd; do $(B)/host/siefs $(B)/sd-siefs.img put $$f /lib/firmware/brcm/$$(basename $$f); done
	python3 tools/mksdcard.py $(B)/sieos-pi$(PI).img --pi $(PI) --kernel $(B)/kernel.bin --initrd $(B)/modules.img \
	    --siefs $(B)/sd-siefs.img --firmware $(FIRMWARE)
	rm -f $(B)/sd-siefs.img
	$(if $(PKGS),,@$(BUDGET) --only $(if $(filter 5,$(PI)),sdcard-pi5,sdcard-image))
	@$(call XZIMG,$(B)/sieos-pi$(PI).img)
# QEMU's raspi4b: the firmware's part (loading the kernel, the modules and the
# device tree) is done by QEMU itself; the card holds the two partitions.
# (QEMU wants a card size that is a power of two; it has no USB or Ethernet
# for this board, and attaches the card to the second SD controller.)
QEMU_PI4 := $(QEMU_A64SYS) -M raspi4b -kernel $(B)/kernel.bin -dtb .hosttools/rpi/bcm2711-rpi-4-b.dtb \
            -initrd $(B)/modules.img -no-reboot
run-pi4: all .hosttools/rpi/bcm2711-rpi-4-b.dtb
	@if [ ! -f $(B)/pi4-qemu.img ]; then \
	    $(B)/host/mkfs.siefs -s 192M -L SIEOS -d $(B)/rootfs $(B)/pi4-siefs.img && \
	    python3 tools/mksdcard.py $(B)/pi4-qemu.img --pi 4 --kernel $(B)/kernel.bin --initrd $(B)/modules.img \
	        --siefs $(B)/pi4-siefs.img --fat 64 --pow2 && rm -f $(B)/pi4-siefs.img; fi
	$(QEMU_PI4) -drive file=$(B)/pi4-qemu.img,if=sd,format=raw -display $(WINDOW) $(SERIAL)
# (the tests use a plain SieFS card, no partitions, so the host tools can check it after)
pi4-test: all $(B)/host/fsck.siefs .hosttools/rpi/bcm2711-rpi-4-b.dtb
	rm -f $(B)/test.img && $(B)/host/mkfs.siefs -s 64M -L SIEOS -d $(B)/rootfs $(B)/test.img >/dev/null
	python3 tools/boottest.py 4 $(B)/host $(B)/test.img $(QEMU_PI4) -drive file=$(B)/test.img,if=sd,format=raw -display none -serial stdio
	python3 tools/crashtest.py 4 $(B)/host $(B)/test.img $(QEMU_PI4) -drive file=$(B)/test.img,if=sd,format=raw -display none -serial stdio
# pi4-sdbench: the SD card's speed on QEMU's raspi4b (bench on a fresh card; SDMIB MiB)
SDMIB ?= 16
SDBSIZE ?= 128M
pi4-sdbench: all $(B)/host/fsck.siefs .hosttools/rpi/bcm2711-rpi-4-b.dtb
	rm -f $(B)/sdb.img && $(B)/host/mkfs.siefs -s $(SDBSIZE) -L SIEOS -d $(B)/rootfs $(B)/sdb.img >/dev/null
	python3 tools/sdbench.py $(B)/host $(B)/sdb.img $(SDMIB) $(QEMU_PI4) -drive file=$(B)/sdb.img,if=sd,format=raw -display none -serial stdio
# sdhci-bench: the SD driver's DMA, interrupt and speed paths on QEMU's virt with a
# standard SD controller on PCI (QEMU's raspi4b controller reports no DMA).
# SDCAPS: its capabilities (0x057834b4: ADMA2 32-bit, High Speed; 0x157834b4: + 64-bit)
SDCAPS ?= 0x157834b4
QEMU_SDHCI = $(QEMU_A64SYS) -M virt,gic-version=2 -cpu $(CPU64) -smp $(SMP) -m 1G -accel tcg,thread=multi \
             -no-reboot -kernel $(B)/kernel.bin -initrd $(B)/modules.img \
             -device sdhci-pci,sd-spec-version=3,capareg=$(SDCAPS) -drive if=none,id=sd0,file=$(B)/sdb.img,format=raw \
             -device sd-card,drive=sd0
sdhci-bench: all $(B)/host/fsck.siefs
	rm -f $(B)/sdb.img && $(B)/host/mkfs.siefs -s $(SDBSIZE) -L SIEOS -d $(B)/rootfs $(B)/sdb.img >/dev/null
	python3 tools/sdbench.py $(B)/host $(B)/sdb.img $(SDMIB) $(QEMU_SDHCI) -display none -serial stdio
.PHONY: sdcard run-pi4 pi4-test pi4-sdbench sdhci-bench

# ---- PCs with UEFI firmware, from a USB key (x86-64; docs/usb.md):
#   make usb          build/sieos-usb.img (and .img.xz, compressed): write it to a USB key; the PC boots it
#                     (SIEOS's own UEFI loader, boot/uefi) and SIEOS uses the
#                     key as its disk: a GPT with the EFI partition and SieFS
#   make run-usb      that key in QEMU, booting through UEFI like a real PC
#   make usb-test     a fresh key in QEMU: first start on the screen, files
#                     written, a second boot finds them; the key is checked
# The image is small (its files + room, about 330 MiB): SIEOS extends its SieFS
# partition to the key's end on the first start. USBDISK=7G: a full-size image
# instead (the key's size; sparse). PKGS="web model ...": with those add-on
# packages (docs/packages.md; model: the assistant's, models/$(MODEL)); USBSCREEN: the preferred screen size. run-usb makes the
# image RUNDISK big first, like a key (it grows on its first start).
# USBBUS: how QEMU attaches the key: usb (QEMU's xHCI and USB storage: the
# real case) or virtio (the image as a plain disk).
USBDISK   ?=
RUNDISK   ?= 7G
USBSCREEN ?= 1920x1080
USBBUS    ?= usb
# UEFI firmware for the virtual PC (the key boots like on a real PC), one file
UEFI_FW   ?= /usr/share/ovmf/OVMF.fd
UEFI_CF   := -std=gnu11 -O2 -ffreestanding -fpic -mgeneral-regs-only -Iinclude -Iboot/uefi
# The loader, compiled and linked by sicc, twice (two addresses), then made a
# PE file by tools/elf2efi.py (its 64-bit addresses become relocations).
$(B)/uefi/BOOTX64.EFI: boot/uefi/start.S boot/uefi/loader.c boot/uefi/efi.h boot/uefi/efi.ld include/mk/boot.h \
                       lib/string.c tools/elf2efi.py $(SICC)
	@mkdir -p $(@D)
	$(SICC) $(UEFI_CF) -c boot/uefi/start.S -o $(@D)/start.o
	$(SICC) $(UEFI_CF) -c boot/uefi/loader.c -o $(@D)/loader.o
	$(SICC) $(UEFI_CF) -c lib/string.c -o $(@D)/string.o
	for a in 0x10000000 0x20000000; do sed "s/BASE/$$a/" boot/uefi/efi.ld > $(@D)/efi-$$a.ld && \
	    $(SICC) --ld -T $(@D)/efi-$$a.ld -o $(@D)/loader-$$a.elf $(@D)/start.o $(@D)/loader.o $(@D)/string.o || exit 1; done
	python3 tools/elf2efi.py $(@D)/loader-0x10000000.elf $(@D)/loader-0x20000000.elf $@
# (a new key each time: what you wrote on the previous image is lost; on the
# real key it stays, since you write the image once)
USBMAKE = python3 tools/mkusb.py $(1) $(2) --efi $(B)/uefi/BOOTX64.EFI --kernel $(B)/kernel.bin \
          --module $(B)/init.elf --module $(B)/con.elf --module $(B)/usb.elf --module $(B)/vblk.elf --module $(B)/fs.elf \
          --mkfs $(B)/host/mkfs.siefs --siefs-tool $(B)/host/siefs --rootfs $(B)/rootfs --screen $(USBSCREEN)
# The Intel Wi-Fi firmware (not part of SIEOS: Intel's, under its own
# licence), fetched once at a pinned commit of the linux-firmware repository,
# each file checked against tools/wifi-firmware.sha256, and copied onto the
# USB key, like the Pis' Wi-Fi firmware: the AX210's (version 89) and the
# 22000 family's AX201 ("hr" radio) for each chip step: Qu B0, Qu C0, QuZ (77).
IWLFW_URL := https://gitlab.com/kernel-firmware/linux-firmware/-/raw/38c1a7096dfb2188f55f342b835f14c362c59409/intel/iwlwifi
IWLFW := $(patsubst %,.hosttools/intel/iwlwifi-%,ty-a0-gf-a0-89.ucode ty-a0-gf-a0.pnvm Qu-b0-hr-b0-77.ucode Qu-c0-hr-b0-77.ucode QuZ-a0-hr-b0-77.ucode)
.hosttools/intel/%: tools/wifi-firmware.sha256
	mkdir -p $(@D) && curl -sfL -o $@.part $(IWLFW_URL)/$*
	echo "$$(grep ' $*$$' tools/wifi-firmware.sha256 | cut -d' ' -f1)  $@.part" | sha256sum -c --quiet && mv $@.part $@
# Their Bluetooth's firmware (and the Pis' Bluetooth patch, for sdcard), the
# same way, each file checked against tools/bt-firmware.sha256: the AX210's;
# the AX201's (legacy boot, hardware variant 19: every ibt-19-* is this one).
BTFW_URL  := https://gitlab.com/kernel-firmware/linux-firmware/-/raw/38c1a7096dfb2188f55f342b835f14c362c59409/intel
BCMFW_URL := https://raw.githubusercontent.com/RPi-Distro/bluez-firmware/6851250bf9d51ff50e3c5b2cf2111e2419d4335b/broadcom
BTFW := $(patsubst %,.hosttools/bt/ibt-%,0041-0041.sfi 0041-0041.ddc 19-0-4.sfi 19-0-4.ddc)
.hosttools/bt/%: tools/bt-firmware.sha256
	mkdir -p $(@D) && curl -sfL -o $@.part $(if $(filter BCM%,$*),$(BCMFW_URL),$(BTFW_URL))/$*
	echo "$$(grep ' $*$$' tools/bt-firmware.sha256 | cut -d' ' -f1)  $@.part" | sha256sum -c --quiet && mv $@.part $@
usb: all $(B)/uefi/BOOTX64.EFI $(B)/host/mkfs.siefs $(B)/host/siefs $(IWLFW) $(BTFW) $(PKGFILES)
	$(call USBMAKE,$(B)/sieos-usb.img,$(if $(USBDISK),--size $(USBDISK))) $(foreach f,$(PKGFILES),--pkg $(f)) \
	    $(foreach f,$(IWLFW) $(BTFW),--put $(f) /lib/firmware/$(notdir $(f)))
	$(if $(USBDISK)$(PKGS),,@$(BUDGET) --only usb-image)
	@$(call XZIMG,$(B)/sieos-usb.img)
QEMU_UEFI = qemu-system-x86_64 -smp $(SMP) -m $(MEM) $(ACCEL) -no-reboot \
           -bios $(UEFI_FW) \
           -drive if=none,id=k,file=$(1),format=raw \
           $(if $(filter usb,$(USBBUS)),-device qemu-xhci -device usb-storage$(,)drive=k$(,)bootindex=0 -device usb-tablet, \
                -device virtio-blk-pci$(,)drive=k$(,)disable-modern=on$(,)bootindex=0) \
           -netdev user,id=n0 -device virtio-net-pci,netdev=n0,disable-modern=on,addr=5
, := ,
run-usb: $(B)/sieos-usb.img
	[ $$(stat -c %s $<) -ge $$(numfmt --from=iec $(RUNDISK)) ] || truncate -s $(RUNDISK) $<
	$(call QEMU_UEFI,$(B)/sieos-usb.img) -display $(WINDOW) $(SERIAL)
$(B)/sieos-usb.img:
	$(MAKE) usb
usb-test: all $(B)/uefi/BOOTX64.EFI $(B)/host/mkfs.siefs $(B)/host/siefs $(B)/host/fsck.siefs
	$(call USBMAKE,$(B)/usb-test.img,--siefs 64)
	python3 tools/usbtest.py $(SMP) $(B)/host $(B)/usb-test.img $(B)/screens $(call QEMU_UEFI,$(B)/usb-test.img) -display none -serial stdio
# run-bt: this PC's own Intel Bluetooth (8087:0032) passed into QEMU, with the
# firmware on the disk (docs/bluetooth.md). Linux loses its Bluetooth while it
# runs, and QEMU needs access to the device (/dev/bus/usb/...): run it yourself.
run-bt: all $(BTFW)
	$(B)/host/siefs $(B)/disk.img mkdir /lib/firmware 2>/dev/null; \
	    for f in $(BTFW); do $(B)/host/siefs $(B)/disk.img put $$f /lib/firmware/$$(basename $$f); done
	$(QEMU) $(SCREEN) -device qemu-xhci -device usb-host,vendorid=0x8087,productid=0x0032 -display $(WINDOW) $(SERIAL)
.PHONY: usb run-usb usb-test run-bt

# install-test: the installer (user/install and the desktop's Install window,
# docs/install.md) in QEMU with UEFI firmware that keeps its variables (OVMF,
# /usr/share/OVMF) on emulated NVMe drives: a fake Debian drive (free space
# used, everything else hashed), the refusals, the boot entry, the installed
# system started alone; a whole drive erased from the window (tools/installtest.py)
install-test: all $(B)/uefi/BOOTX64.EFI $(B)/host/mkfs.siefs $(B)/host/siefs $(B)/host/fsck.siefs
	$(call USBMAKE,$(B)/install-usb.img,)
	python3 tools/installtest.py $(SMP) $(B)/host $(B)/install-usb.img $(B)/install-test $(ACCEL)
.PHONY: install-test

# usb-dev-test: the USB stack itself (tools/usbdevtest.py), on both architectures:
# SIEOS's only disk on a USB key (no virtio disk), the first start typed on a USB
# keyboard, bench, the USB server killed during fsloop, a second USB disk
# plugged / unplugged / plugged again, a second boot. Booted directly (no UEFI):
# x86-64 with the kernel and modules from QEMU; arm64 on virt, xHCI on PCIe (ECAM).
USBDEV_QEMU_x86_64 = qemu-system-x86_64 -smp $(SMP) -m $(MEM) $(ACCEL) -no-reboot -kernel $(B)/kernel.bin \
           -initrd "$(B)/init.elf,$(B)/con.elf,$(B)/usb.elf,$(B)/vblk.elf,$(B)/fs.elf" -vga none
USBDEV_QEMU_arm64 = $(QEMU_A64SYS) -M virt,gic-version=2 -cpu $(CPU64) -smp $(SMP) -m $(MEM) \
           -accel tcg,thread=multi -no-reboot -kernel $(B)/kernel.bin -initrd $(B)/modules.img
usb-dev-test: all $(B)/host/fsck.siefs $(if $(filter arm64,$(ARCH)),$(B)/modules.img)
	rm -f $(B)/usbdev.img && $(B)/host/mkfs.siefs -s $(TESTDISK) -L SIEOS -d $(B)/rootfs $(B)/usbdev.img >/dev/null
	python3 tools/usbdevtest.py $(SMP) $(B)/host $(B)/usbdev.img $(USBDEV_QEMU_$(ARCH)) -display none -serial stdio
.PHONY: usb-dev-test

# nvme-test: the NVMe driver (user/vblk/nvme.c) on QEMU's NVMe drives, both architectures:
# a blank one skipped, SIEOS's disk the SieFS partition of a GPT on the second; bench
# (NVMEMIB MiB), a file written, the partition checked on the host (tools/nvmetest.py)
NVMEMIB ?= 64
nvme-test: all $(B)/host/fsck.siefs $(B)/host/siefs $(if $(filter arm64,$(ARCH)),$(B)/modules.img)
	rm -f $(B)/nvme-siefs.img && $(B)/host/mkfs.siefs -s 256M -L SIEOS -d $(B)/rootfs $(B)/nvme-siefs.img >/dev/null
	python3 tools/nvmetest.py $(B)/host $(B)/nvme-siefs.img $(NVMEMIB) $(USBDEV_QEMU_$(ARCH)) -display none -serial stdio
.PHONY: nvme-test

# grow-test: a small image on a bigger disk (GROWDISK) grows to fill it on the
# first start (tools/growtest.py; docs/usb.md): power cuts during the grow, then
# a whole run; x86-64 and arm64 (virt): a USB key image (GPT) as a virtio disk;
# arm64 also a Pi 4 card (MBR) on raspi4b. gpt-test: user/lib/gpt.c on the host.
GROWDISK ?= 1G
$(B)/host/gpt-test: tests/gpt/test.c user/lib/gpt.c include/mk/gpt.h
	@mkdir -p $(@D)
	gcc $(HOSTCFLAGS) -Iinclude -o $@ tests/gpt/test.c user/lib/gpt.c
gpt-test: $(B)/host/gpt-test
	$(B)/host/gpt-test
GROWKEY = python3 tools/mkusb.py $(B)/grow.img --siefs 64 --efi $(if $(filter x86_64,$(ARCH)),$(B)/uefi/BOOTX64.EFI,$(B)/kernel.bin) \
          --kernel $(B)/kernel.bin $(foreach m,init con usb vblk fs,--module $(B)/$(m).elf) \
          --mkfs $(B)/host/mkfs.siefs --siefs-tool $(B)/host/siefs --rootfs $(B)/rootfs --pkg $(PKGDIR)/python.pkg >/dev/null
grow-test: all gpt-test $(B)/host/mkfs.siefs $(B)/host/siefs $(B)/host/fsck.siefs $(if $(filter x86_64,$(ARCH)),$(B)/uefi/BOOTX64.EFI,$(B)/modules.img .hosttools/rpi/bcm2711-rpi-4-b.dtb)
	rm -f $(B)/grow.img && $(GROWKEY)
	python3 tools/growtest.py $(SMP) $(B)/host $(B)/grow.img $(GROWDISK) $(subst $(B)/disk.img,$(B)/grow.img,$(QEMU)) -display none -vga none -serial stdio
ifeq ($(ARCH),arm64)
	rm -f $(B)/grow-siefs.img $(B)/grow.img && $(B)/host/mkfs.siefs -s 64M -L SIEOS -d $(B)/rootfs $(B)/grow-siefs.img >/dev/null
	$(PKG) install $(B)/host/siefs $(B)/grow-siefs.img $(PKGDIR)/python.pkg >/dev/null
	python3 tools/mksdcard.py $(B)/grow.img --pi 4 --kernel $(B)/kernel.bin --initrd $(B)/modules.img --siefs $(B)/grow-siefs.img --fat 64 --pow2 >/dev/null
	python3 tools/growtest.py 4 $(B)/host $(B)/grow.img $(GROWDISK) $(QEMU_PI4) -drive file=$(B)/grow.img,if=sd,format=raw -display none -serial stdio
endif
.PHONY: grow-test gpt-test

# ---- SieFS, the file system (siefs/): host tools, tests, and a check that
# the library also builds the way SIEOS programs are built.
#   make siefs-tools         build/host/{mkfs.siefs,fsck.siefs,siefs-dump,siefs}
#   make siefs-test          unit, model, crash and corruption tests, with measurements
#   make siefs-freestanding  compile the library with the SIEOS flags (no C library)
HOSTCFLAGS  := -std=gnu11 -O2 -g -Wall -Wextra -Isiefs -Itools/siefs -Itools -Iinclude
SIEFS_LIB   := siefs/crc.c siefs/tree.c siefs/space.c siefs/fs.c siefs/vol.c siefs/crypt.c siefs/check.c lib/fmt.c lib/aead.c lib/aes.c lib/chacha20.c
SIEFS_H     := siefs/siefs.h siefs/siefs_int.h tools/siefs/host.h include/mk/crypto.h
SIEFS_TOOLS := mkfs.siefs fsck.siefs siefs-dump siefs
SIEFS_FCFLAGS := -std=gnu11 -O2 -Wall -Wextra -ffreestanding -fno-stack-protector -fno-pic \
           -fno-asynchronous-unwind-tables -fno-tree-loop-distribute-patterns -mgeneral-regs-only -Iinclude -Isiefs

siefs-tools: $(SIEFS_TOOLS:%=$(B)/host/%)
$(B)/host/%: tools/siefs/%.c tools/siefs/host.c tools/hostdir.c tools/siefs/hostlib.c $(SIEFS_LIB) $(SIEFS_H)
	@mkdir -p $(@D)
	gcc $(HOSTCFLAGS) -o $@ $< tools/siefs/host.c tools/hostdir.c $(SIEFS_LIB) tools/siefs/hostlib.c
$(B)/host/siefs-test: tests/siefs/test.c $(SIEFS_LIB) $(SIEFS_H)
	@mkdir -p $(@D)
	gcc $(HOSTCFLAGS) -o $@ tests/siefs/test.c $(SIEFS_LIB) tools/siefs/hostlib.c
siefs-test: $(B)/host/siefs-test siefs-freestanding
	$(B)/host/siefs-test

# Freestanding: compile as SIEOS does, then make sure nothing outside the
# library is needed but memcpy & co. (lib/string.c) and vformat (lib/fmt.c).
siefs-freestanding: $(SIEFS_LIB:%.c=$(B)/siefs-fs/%.o) $(B)/siefs-fs/lib/string.o
	@ld -r -o $(B)/siefs-fs/siefs.o $^
	@u=$$(nm -u $(B)/siefs-fs/siefs.o); if [ -n "$$u" ]; then echo "siefs: undefined symbols: $$u"; exit 1; fi
	@size $(B)/siefs-fs/siefs.o | tail -1 | awk '{print "siefs library, freestanding -O2: " $$1+$$2+$$3 " bytes (text " $$1 ")"}'
$(B)/siefs-fs/%.o: %.c $(SIEFS_H)
	@mkdir -p $(@D)
	gcc $(SIEFS_FCFLAGS) -c $< -o $@

.PHONY: siefs-tools siefs-test siefs-freestanding

# ---- the crypto library (lib/blake2b.c, chacha20.c, argon2.c, sha1.c, zlib.c;
# SSH's ed25519.c and Poly1305): official test vectors, BLAKE2b and zlib
# against independent implementations, Argon2id timing.
CRYPTO_SRC := lib/blake2b.c lib/chacha20.c lib/argon2.c lib/ed25519.c lib/x25519.c lib/sha2.c lib/aead.c lib/aes.c lib/sha1.c lib/zlib.c lib/string.c lib/pubkey.c lib/btcrypt.c
$(B)/host/crypto-test: tests/crypto/test.c $(CRYPTO_SRC) include/mk/crypto.h include/mk/zlib.h
	@mkdir -p $(@D)
	gcc $(HOSTCFLAGS) -o $@ tests/crypto/test.c $(CRYPTO_SRC)
crypto-test: $(B)/host/crypto-test
	$(B)/host/crypto-test
	python3 tests/crypto/check.py $(B)/host/crypto-test
.PHONY: crypto-test

# ---- Bluetooth (docs/bluetooth.md): btd's stack on the host, driven by
# scripted HCI traces (tests/bt/hcitest.c: classic pairing and HID, LE SMP
# and HID over GATT); hidrep.c and the stand-in mk.h copied beside it.
BT_STACK := $(patsubst %,user/btd/%.c,hci l2cap smp input sdp a2dp avrcp sbc rfcomm obex)
$(B)/host/bt-test: tests/bt/hcitest.c tests/bt/btmk.h $(BT_STACK) user/btd/btd.h user/lib/hidrep.c user/lib/hidrep.h lib/btcrypt.c lib/aes.c lib/pubkey.c lib/sha2.c lib/chacha20.c lib/string.c include/mk/*.h
	@mkdir -p $(B)/host/bt
	cp user/lib/hidrep.c user/lib/hidrep.h $(B)/host/bt/ && cp tests/bt/btmk.h $(B)/host/bt/mk.h
	gcc $(HOSTCFLAGS) -I$(B)/host/bt -Iuser/btd -o $@ tests/bt/hcitest.c $(BT_STACK) $(B)/host/bt/hidrep.c lib/btcrypt.c lib/aes.c lib/pubkey.c lib/sha2.c lib/chacha20.c lib/string.c -lm -ldl
bt-test: $(B)/host/bt-test
	$(B)/host/bt-test
.PHONY: bt-test

# ---- the AML interpreter (user/lib/aml.c) on the host: tables made with iasl
# from tests/aml/*.asl (laptop patterns: Intel's reference firmware as on
# Lenovo's Legion, constants, methods; an embedded controller and battery).
$(B)/host/aml-test: tests/aml/test.c user/lib/aml.c user/lib/aml.h
	@mkdir -p $(@D)
	gcc $(HOSTCFLAGS) -DAML_HOST -Iuser/lib -o $@ tests/aml/test.c user/lib/aml.c
# ---- audiod's codec side (codec.c, eld.h) on the host: the laptop's real
# codecs (their /proc/asound dumps) answered by a fake, two real EDIDs (tests/hdmi)
$(B)/host/hdmi-test: tests/hdmi/test.c tests/hdmi/edid.h user/audiod/codec.c user/lib/eld.h
	@mkdir -p $(@D)
	gcc $(HOSTCFLAGS) -Iuser/lib -o $@ tests/hdmi/test.c
hdmi-test: $(B)/host/hdmi-test
	$(B)/host/hdmi-test tests/hdmi
.PHONY: hdmi-test
# ---- the Raspberry Pis' sound (audiod's pi.c) on the host: QEMU has none of
# it, so the whole audiod against a played Pi, on the boards' device trees (tests/pisound)
$(B)/host/pisound-test: tests/pisound/test.c tests/pisound/mk.h tests/pisound/pci.h user/audiod/audiod.c user/audiod/pi.c user/audiod/codec.c user/lib/eld.h lib/fdt.c
	@mkdir -p $(@D)
	gcc $(HOSTCFLAGS) -Itests/pisound -Iuser/lib -o $@ tests/pisound/test.c lib/fdt.c -lm
pisound-test: $(B)/host/pisound-test .hosttools/rpi/boot/bcm2711-rpi-4-b.dtb .hosttools/rpi/boot/bcm2712-rpi-5-b.dtb
	$(B)/host/pisound-test .hosttools/rpi/boot/bcm2711-rpi-4-b.dtb .hosttools/rpi/boot/bcm2712-rpi-5-b.dtb
.PHONY: pisound-test
# ---- the Intel display's monitor hot-plug (igfx.c's screen_plug) on the host:
# QEMU has no Intel GPU, so a fake display engine and monitors (tests/igfx)
$(B)/host/igfx-test: tests/igfx/test.c tests/igfx/mk.h tests/hdmi/edid.h user/atlas/igfx.c user/lib/eld.h
	@mkdir -p $(@D)
	gcc $(HOSTCFLAGS) -DIGFX_HOST -Itests/igfx -Iuser/lib -o $@ tests/igfx/test.c
igfx-test: $(B)/host/igfx-test
	$(B)/host/igfx-test
.PHONY: igfx-test
aml-test: $(B)/host/aml-test
	sh tests/aml/check.sh $(B)/host/aml-test
.PHONY: aml-test

# ---- USB cameras and the keyboard light (user/usb/uvc.c, kbl.c) on the host:
# QEMU has no USB camera, so the laptop's own descriptors (tests/camera) and
# synthetic packets: parsing, frame assembly, YUY2 -> RGB, the light's check.
$(B)/host/camera-test: tests/camera/test.c user/usb/uvc.c user/usb/kbl.c
	@mkdir -p $(@D)
	gcc $(HOSTCFLAGS) -DUSB_HOST -o $@ tests/camera/test.c
camera-test: $(B)/host/camera-test
	$(B)/host/camera-test tests/camera
.PHONY: camera-test
# ---- USB keyboards with a touchpad on one interface (user/usb/hid.c,
# user/lib/hidrep.c) on the host: a Surface Type Cover's kind of report
# descriptor (tests/hid), the protocol and touchpad mode chosen, its reports.
$(B)/host/hid-test: tests/hid/test.c tests/hid/mk.h user/usb/hid.c user/usb/usb.h user/lib/hidrep.c user/lib/hidrep.h include/mk/*.h
	@mkdir -p $(B)/host/hid
	cp user/usb/hid.c user/usb/usb.h user/lib/hidrep.c user/lib/hidrep.h tests/hid/mk.h $(B)/host/hid/
	gcc $(HOSTCFLAGS) -I$(B)/host/hid -o $@ tests/hid/test.c $(B)/host/hid/hidrep.c
hid-test: $(B)/host/hid-test
	$(B)/host/hid-test tests/hid
.PHONY: hid-test
# ---- the Surface Aggregator's protocol (user/acpid/ssam.c) on the host,
# against a pretend SAM (tests/ssam): requests, ACKs, NAKs, lost and bad
# frames, frames sent twice, events.
$(B)/host/ssam-test: tests/ssam/test.c user/acpid/ssam.c user/acpid/ssam.h
	@mkdir -p $(@D)
	gcc $(HOSTCFLAGS) -DSSAM_HOST -Iuser/acpid -o $@ tests/ssam/test.c user/acpid/ssam.c
ssam-test: $(B)/host/ssam-test
	$(B)/host/ssam-test
.PHONY: ssam-test
# ---- a Surface's touch screen (user/ipts: the iTouch MEI, HBM, the IPTS
# client) on the host, against a pretend ME (tests/ipts).
$(B)/host/ipts-test: tests/ipts/test.c tests/hid/mk.h user/ipts/ipts.c user/lib/hidrep.c user/lib/hidrep.h include/mk/*.h
	@mkdir -p $(B)/host/ipts
	cp user/lib/hidrep.c user/lib/hidrep.h tests/hid/mk.h $(B)/host/ipts/
	gcc $(HOSTCFLAGS) -I$(B)/host/ipts -Iuser/ipts -o $@ tests/ipts/test.c $(B)/host/ipts/hidrep.c
ipts-test: $(B)/host/ipts-test
	$(B)/host/ipts-test
.PHONY: ipts-test

# ---- sicc, the SIEOS C compiler (cc/, docs/cc.md): compiler, assembler and
# linker in one program, written for SIEOS.
#   make cc             build/host/sicc (built by the host compiler)
#   make cc-test        test programs (sicc and the host compiler must agree), bad programs
#                       (the right error at the right place), random expressions
#   make cc-bench       code speed and size against the host compiler
#   make cc-bootstrap   sicc compiles itself twice: the two results must be identical
#   make cc-sieos       all of SIEOS compiled, assembled and linked by sicc (build-sicc/), then its tests
#   make cc-a64-test    the tests for AArch64, under emulation (QEMU_A64=path of qemu-aarch64)
#   make cc-a64-bootstrap  sicc for AArch64 compiles itself (emulated): stages 2 and 3 identical
cc: $(SICC)
$(SICC): $(SICC_SRC:%=cc/%.c) cc/*.inc cc/sicc.h cc/ir.h cc/sys.h cc/include/*.h
	@mkdir -p $(@D)
	gcc -std=gnu11 -O2 -Wall -Wextra -o $@ $(SICC_SRC:%=cc/%.c)
	rm -rf $(B)/host/sicc-include && cp -r cc/include $(B)/host/sicc-include
cc-test: $(SICC)
	OUT=$(B)/cc-tests tests/cc/run.sh $(SICC)
	tests/cc/errors.sh $(SICC)
	OUT=$(B)/cc-fuzz python3 tests/cc/fuzz.py $(SICC) 30
	OUT=$(B)/cc-cfuzz python3 tests/cc/cfuzz.py $(SICC) 30
	OUT=$(B)/cc-abi python3 tests/cc/abigen.py $(SICC) 60
# stage 2: sicc's sources compiled by sicc (linked by the host, with its C library); stage 3: by stage 2
cc-bootstrap: $(SICC)
	@for st in 2 3; do \
	    prev=$$([ $$st = 2 ] && echo $(SICC) || echo $(B)/cc-boot/sicc2); \
	    mkdir -p $(B)/cc-boot/s$$st; \
	    for f in $(SICC_SRC); do $$prev -O2 -c -o $(B)/cc-boot/s$$st/$$f.o cc/$$f.c || exit 1; done; \
	    gcc -no-pie -o $(B)/cc-boot/sicc$$st $(SICC_SRC:%=$(B)/cc-boot/s$$st/%.o) || exit 1; \
	    rm -rf $(B)/cc-boot/sicc-include && cp -r cc/include $(B)/cc-boot/sicc-include; \
	done
	cmp $(B)/cc-boot/sicc2 $(B)/cc-boot/sicc3 && echo "bootstrap: stage 2 and stage 3 are identical"
	OUT=$(B)/cc-boot/tests tests/cc/run.sh $(B)/cc-boot/sicc3
# SIEOS by sicc: wrappers named gcc/ld/ar/objcopy send SIEOS's work to sicc (the
# host tools, which run on the development machine, still use the host compiler)
SB := build-sicc
cc-sieos: $(SICC)
	@mkdir -p $(SB)/bin
	@printf '#!/bin/sh\ncase " $$* " in *" llm/"*) ;; *" -ffreestanding "*) exec %s "$$@";; esac\nPATH="%s" exec %s "$$@"\n' $(CURDIR)/$(SICC) "$$PATH" $$(command -v gcc) > $(SB)/bin/gcc
	@printf '#!/bin/sh\nexec %s --ld "$$@"\n' $(CURDIR)/$(SICC) > $(SB)/bin/ld
	@printf '#!/bin/sh\nexec %s --ar "$$@"\n' $(CURDIR)/$(SICC) > $(SB)/bin/ar
	@printf '#!/bin/sh\nexec %s --objcopy "$$@"\n' $(CURDIR)/$(SICC) > $(SB)/bin/objcopy
	@chmod +x $(SB)/bin/*
	$(MAKE) B=$(SB) PATH=$(CURDIR)/$(SB)/bin:$$PATH NOBUDGET=1 all
	$(MAKE) B=$(SB) PATH=$(CURDIR)/$(SB)/bin:$$PATH NOBUDGET=1 test
cc-bench: $(SICC)
	OUT=$(B)/cc-bench tests/cc/bench/run.sh $(SICC)
# AArch64, under QEMU's user-mode emulator (a host tool for tests only): the one
# on the PATH, else a private copy unpacked in .hosttools/ (not in git)
QEMU_A64 ?= $(shell command -v qemu-aarch64 || echo $(CURDIR)/.hosttools/usr/bin/qemu-aarch64)
cc-a64-test: $(SICC)
	OUT=$(B)/cc-a64/tests tests/cc/run_a64.sh $(SICC) $(QEMU_A64) -O0
	OUT=$(B)/cc-a64/tests tests/cc/run_a64.sh $(SICC) $(QEMU_A64) -O2
	tests/cc/errors.sh $(SICC) --target=aarch64
	OUT=$(B)/cc-a64/enc python3 tests/cc/a64/enc.py $(SICC)
	OUT=$(B)/cc-a64/abi python3 tests/cc/a64/abi_a64.py $(SICC) $(QEMU_A64) 60
	QEMU=$(QEMU_A64) OUT=$(B)/cc-a64/fuzz python3 tests/cc/fuzz.py $(SICC) 30
	QEMU=$(QEMU_A64) OUT=$(B)/cc-a64/cfuzz python3 tests/cc/cfuzz.py $(SICC) 30
# stage 2: sicc for AArch64, compiled by sicc; stage 3: by stage 2 (emulated); identical
cc-a64-bootstrap: $(SICC)
	OUT=$(B)/cc-a64/boot tests/cc/a64/bootstrap.sh $(SICC) $(QEMU_A64)
.PHONY: cc cc-test cc-bootstrap cc-sieos cc-bench cc-a64-test cc-a64-bootstrap

# ---- The language-model engine (llm/, docs/llm.md): host tools and tests.
# The engine is portable C (no C library); the tools give it memory, files
# and threads (tools/llm/host.c, ISO C). Models go in models/ (not in git).
LLM_SRC  := gguf quant model tok chat math
LLM_CF   := -std=gnu11 -O2 -Wall -Wextra -Iinclude -fno-math-errno
LLM_OBJ  := $(LLM_SRC:%=$(B)/llm/%.o) $(B)/llm/string.o
$(B)/llm/%.o: llm/%.c llm/llm.h llm/internal.h
	@mkdir -p $(@D)
	gcc $(LLM_CF) -c $< -o $@
$(B)/llm/string.o: lib/string.c
	@mkdir -p $(@D)
	gcc $(LLM_CF) -c $< -o $@
$(B)/llm/%: tools/llm/%.c tools/llm/host.c tools/llm/host.h $(LLM_OBJ)
	gcc -std=c11 -O2 -Wall -Wextra -o $@ $< tools/llm/host.c $(LLM_OBJ)
llm: $(B)/llm/llm-run $(B)/llm/llm-info
llm-test: llm
	tests/llm/run.sh $(B)/llm
llm-bench: llm
	tests/llm/bench.sh $(B)/llm
# the engine as SIEOS's servers will build it: freestanding, nothing but lib/string.c
llm-freestanding:
	@mkdir -p $(B)/llm-fs
	@for f in $(LLM_SRC); do gcc -std=gnu11 -O2 -Wall -Wextra -ffreestanding -fno-stack-protector -fno-pic \
	    -fno-asynchronous-unwind-tables -fno-math-errno -Iinclude -c llm/$$f.c -o $(B)/llm-fs/$$f.o || exit 1; done
	@ld -r -o $(B)/llm-fs/llm.o $(LLM_SRC:%=$(B)/llm-fs/%.o) && \
	 nm -u $(B)/llm-fs/llm.o | grep -v -E ' (memset|memcpy|memmove|memcmp|strlen|strcmp|strchr|strlcpy)$$' \
	 && { echo "llm: unexpected outside symbols above"; exit 1; } || echo "llm: freestanding build ok, size: $$(size $(B)/llm-fs/llm.o | tail -1 | cut -f1) bytes of code"
# The NEON kernels (llm/neon.c), built by sicc for AArch64, run under the emulator
llm-neon-test: $(SICC)
	OUT=$(B)/llm-neon tests/llm/neon.sh $(SICC) $(QEMU_A64)
.PHONY: llm llm-test llm-bench llm-freestanding llm-neon-test

# ---- the network (docs/net.md): the TLS crypto against official vectors and
# openssl-made signatures (host), then the whole stack in SIEOS: DHCP, ping,
# DNS, HTTP, a listening socket, HTTPS (real sites and a test CA), the
# network commands (ping, host, ifconfig, netstat, nc, wget...), sia's
# remote backend against a mock server, a netd restart. NET_OFFLINE=1 skips
# the real sites. net-nic-test: the essentials (DHCP, ping, DNS, HTTP,
# HTTPS) on each other kind of card, MACHINE:CARD (x86-64: the default cards
# of QEMU's "pc" and "q35", virtio 1.0 without the legacy interface; arm64:
# virtio on PCIe, what "-nic user" gives on virt).
NET_CRYPTO := lib/sha2.c lib/sha1.c lib/md5.c lib/blake2s.c user/wifi/wpa.c lib/aead.c lib/aes.c lib/x25519.c lib/pksign.c lib/chacha20.c lib/string.c
$(B)/host/net-crypto-test: tests/net/crypto.c $(NET_CRYPTO) include/mk/crypto.h
	@mkdir -p $(@D)
	gcc $(HOSTCFLAGS) -o $@ tests/net/crypto.c $(NET_CRYPTO)
# tls.c and x509.c themselves on the host (tests/net/tlsmk.h for mk.h), against openssl s_server
TLS_HOST := user/lib/tls.c user/lib/x509.c user/lib/net.h tests/net/tlsmk.h tests/net/tlsclient.c
$(B)/host/tlsclient: $(TLS_HOST) $(NET_CRYPTO) include/mk/crypto.h
	@mkdir -p $(B)/host/tls
	cp user/lib/tls.c user/lib/x509.c user/lib/net.h tests/net/tlsclient.c $(B)/host/tls/ && cp tests/net/tlsmk.h $(B)/host/tls/mk.h
	gcc $(HOSTCFLAGS) -o $@ $(B)/host/tls/tlsclient.c $(B)/host/tls/tls.c $(B)/host/tls/x509.c $(NET_CRYPTO)
net-crypto-test: $(B)/host/net-crypto-test $(B)/host/tlsclient
	python3 tests/net/gen.py $(B)/host/sigvec.txt
	$(B)/host/net-crypto-test $(B)/host/sigvec.txt
	python3 tests/net/tls.py $(B)/host/tlsclient
net-test: all $(B)/host/fsck.siefs net-crypto-test
	rm -f $(B)/test.img && $(B)/host/mkfs.siefs -s 128M -L SIEOS -d $(B)/rootfs $(B)/test.img >/dev/null
	python3 tools/nettest.py $(SMP) $(B)/host $(B)/test.img $(subst $(B)/disk.img,$(B)/test.img,$(QEMU)) -display none -vga none -serial stdio
NICS_x86_64 := pc:e1000 q35:e1000e pc:virtio-net-pci,disable-legacy=on q35:virtio-net-pci,disable-legacy=on
NICS_arm64  := virt:virtio-net-pci
net-nic-test: all $(B)/host/fsck.siefs
	for n in $(NICS_$(ARCH)); do \
	    rm -f $(B)/test.img && $(B)/host/mkfs.siefs -s 128M -L SIEOS -d $(B)/rootfs $(B)/test.img >/dev/null && \
	    NET_QUICK=1 NET_NIC=$${n#*:} NET_MACHINE=$(if $(filter x86_64,$(ARCH)),$${n%%:*}) \
	    python3 tools/nettest.py $(SMP) $(B)/host $(B)/test.img $(subst $(B)/disk.img,$(B)/test.img,$(QEMU)) -display none -vga none -serial stdio || exit 1; \
	done
.PHONY: net-crypto-test net-test net-nic-test
# ssh-test: sshd and ssh against OpenSSH, both ways (docs/ssh.md, tools/sshtest.py)
ssh-test: all
	rm -f $(B)/test.img && $(B)/host/mkfs.siefs -s 128M -L SIEOS -d $(B)/rootfs $(B)/test.img >/dev/null
	python3 tools/sshtest.py $(SMP) $(B)/host $(B)/test.img $(subst $(B)/disk.img,$(B)/test.img,$(QEMU)) -display none -vga none -serial stdio
.PHONY: ssh-test

# files-test: /bin/files against an FTP and an SMB2 server on the host
# (tools/ftpserver.py, tools/smbserver.py), files compared byte for byte there
files-test: all $(B)/host/fsck.siefs
	rm -f $(B)/test.img && $(B)/host/mkfs.siefs -s 128M -L SIEOS -d $(B)/rootfs $(B)/test.img >/dev/null
	python3 tools/filestest.py $(SMP) $(B)/test.img $(subst $(B)/disk.img,$(B)/test.img,$(QEMU)) -display none -vga none -serial stdio
.PHONY: files-test

# vpn-test: /bin/vpn against the Linux kernel's WireGuard and openvpn servers, in a
# user and network namespace of the test's own (tools/vpntest.py; no root needed)
vpn-test: all $(B)/host/fsck.siefs
	rm -f $(B)/test.img && $(B)/host/mkfs.siefs -s 128M -L SIEOS -d $(B)/rootfs $(B)/test.img >/dev/null
	python3 tools/vpntest.py $(SMP) $(B)/test.img $(subst $(B)/disk.img,$(B)/test.img,$(QEMU)) -display none -vga none -serial stdio
.PHONY: vpn-test

# mail-test: Mail (the window and /bin/mail) against a mail server on the host
# (tools/mailserver.py: IMAP, POP3, SMTP over TLS; a test CA on the test disk only)
mail-test: all $(B)/host/fsck.siefs
	rm -f $(B)/test.img && $(B)/host/mkfs.siefs -s 128M -L SIEOS -d $(B)/rootfs $(B)/test.img >/dev/null
	python3 tools/mailtest.py $(SMP) $(B)/screens $(B)/test.img $(B)/host $(subst $(B)/disk.img,$(B)/test.img,$(QEMU)) $(SCREEN) -display none -serial stdio
.PHONY: mail-test

# ---- add-on packages (docs/packages.md, tools/pkg.py): what is not in the
# base system, one file each in $(B)/pkg; /bin/pkg installs them on SIEOS,
# PKGS="..." into a new disk, key or card (above).
#   make pkg-web pkg-python pkg-scriptures pkg-model
PKGVER   ?= $(shell date +%Y%m%d)
# model: the assistant's default model (PKGMODEL= another of models/; model.name: which one the package has)
PKGMODEL ?= $(MODEL)
PY_EXAMPLES := $(wildcard user/python/examples/*.py)
$(PKGDIR)/python.pkg: $(B)/python.elf user/python/python.app $(PY_EXAMPLES) tools/pkg.py
	@mkdir -p $(@D)
	$(PKG) build $@ python $(PKGVER) --summary "Python (MicroPython), with examples" --dir /src/python --file $(B)/python.elf /bin/python 755 \
	    --file user/python/python.app /etc/apps/python.app 644 $(foreach f,$(PY_EXAMPLES),--file $(f) /src/python/$(notdir $(f)) 644)
$(PKGDIR)/scriptures.pkg: $(B)/scriptures.elf $(SCR_FONTS) user/scriptures/scriptures.app tools/pkg.py
	@mkdir -p $(@D)
	$(PKG) build $@ scriptures $(PKGVER) --summary "The scriptures reader (Gospel Library), with its fonts" --file $(B)/scriptures.elf /bin/scriptures 755 \
	    $(foreach f,$(SCR_FONTS),--file $(f) /lib/fonts/$(notdir $(f)) 644) --file user/scriptures/scriptures.app /etc/apps/scriptures.app 644
# web: /bin/web, WebKit's process names linked to it, the fonts, their
# configuration, the MIME types of local files, the toolbar, Web.app
$(PKGDIR)/web.pkg: $(WB)/web $(WEB_BASE) $(WEB_DATA) user/web/web.app tools/pkg.py
	@mkdir -p $(@D)
	$(PKG) build $@ web $(PKGVER) --summary "The web browser (WPE WebKit)" $(foreach d,/usr /usr/libexec $(WK_EXEC) /usr/share /usr/share/mime /lib/web /etc/fonts,--dir $(d)) \
	    --file $(WB)/web.strip /bin/web 755 $(foreach p,WPEWebProcess WPENetworkProcess,--link /bin/web $(WK_EXEC)/$(p)) \
	    $$(for f in $(WB)/fonts/*.ttf; do echo --file $$f /lib/fonts/$${f##*/} 644; done) \
	    --file user/web/fonts.conf /etc/fonts/fonts.conf 644 --file user/web/mime-globs2 /usr/share/mime/globs2 644 \
	    $(foreach f,$(WEB_DATA),--file $(f) /lib/web/$(notdir $(f)) 644) --file user/web/web.app /etc/apps/web.app 644
$(PKGDIR)/model.name: FORCE
	@mkdir -p $(@D); echo $(PKGMODEL) | cmp -s - $@ || echo $(PKGMODEL) > $@
$(PKGDIR)/model.pkg: models/$(PKGMODEL) $(PKGDIR)/model.name tools/pkg.py
	@mkdir -p $(@D)
	$(PKG) build $@ model $(PKGVER) --summary "The assistant's language model" --dir /models --file models/$(PKGMODEL) /models/$(PKGMODEL) 644
# model-large: a larger model, optional (on no image): it replaces the package model
MODELBIG := smollm2-1.7b-instruct-q4_k_m.gguf
$(PKGDIR)/model-large.pkg: models/$(MODELBIG) tools/pkg.py
	@mkdir -p $(@D)
	$(PKG) build $@ model-large $(PKGVER) --summary "A larger language model for the assistant (1.7B), in place of model" --replaces model \
	    --dir /models --file $< /models/$(MODELBIG) 644
include user/doom/doom.mk
include user/gl/gl.mk
include user/music/music.mk
pkg-%: $(PKGDIR)/%.pkg
	@$(PKG) show $< | sed -n 's/^\(name\|version\|size\) //p' | tr '\n' ' '; echo "-> $<, $$(du -k $< | cut -f1) KiB"
# pkg-disk: the packages PKGS onto $(B)/disk.img (make first; never while QEMU runs on it)
pkg-disk: $(B)/disk.img $(PKGFILES)
	$(PKG) install $(B)/host/siefs $(B)/disk.img $(PKGFILES)
# images: every image, all with the same packages (APPS): the PC's and QEMU's
# arm64 disks (updated, files on them kept), the USB key, the Pi 4's and the
# Pi 5's cards; then tools/imgcheck.py compares what is in them.
images:
	$(MAKE) ARCH=x86_64 usb
	$(MAKE) ARCH=x86_64 pkg-disk
	$(MAKE) ARCH=arm64 PI=4 sdcard
	$(MAKE) ARCH=arm64 PI=5 sdcard
	$(MAKE) ARCH=arm64 pkg-disk
	$(MAKE) images-check
images-check:
	python3 tools/imgcheck.py build/host/siefs $(APPS) -- build/disk.img build/sieos-usb.img build-arm64/disk.img build-arm64/sieos-pi4.img build-arm64/sieos-pi5.img
.PHONY: pkg-disk images images-check

# repo: the packages published in repo/ARCH with their index, both architectures:
# the folder to put on the web server as https://www.sieos.org/repo, where
# pkg search, install NAME and upgrade look. Unchanged packages keep their
# version. REPOPKGS: which (doom, gl, music and web too once they are built,
# model and model-large if their files are in models/: these packages are for the web server, not git; what is in repo/ stays)
REPOPKGS ?= python scriptures songs $(if $(wildcard $(B)/doom/doom),doom) $(if $(wildcard $(B)/gl/gldemo),gl) $(if $(wildcard $(B)/music/music),music) $(if $(wildcard $(WB)/web),web) $(if $(wildcard models/$(PKGMODEL)),model) $(if $(wildcard models/$(MODELBIG)),model-large)
repo:
	$(MAKE) ARCH=x86_64 repo-arch
	$(MAKE) ARCH=arm64 repo-arch
repo-arch: $(foreach p,$(REPOPKGS),$(PKGDIR)/$(p).pkg)
	$(PKG) repo repo/$(ARCH) $^
# repo-test: pkg against a copy of repo/ on the host's web server (tools/repotest.py)
repo-test: all
	rm -f $(B)/test.img && $(B)/host/mkfs.siefs -s 128M -L SIEOS -d $(B)/rootfs $(B)/test.img >/dev/null
	python3 tools/repotest.py $(SMP) $(B)/test.img repo/$(ARCH) $(subst $(B)/disk.img,$(B)/test.img,$(QEMU)) -display none -vga none -serial stdio
# pkg-gui-test: the Packages window against the same (tools/pkgguitest.py)
pkg-gui-test: all
	rm -f $(B)/test.img && $(B)/host/mkfs.siefs -s 128M -L SIEOS -d $(B)/rootfs $(B)/test.img >/dev/null
	python3 tools/pkgguitest.py $(SMP) $(B)/screens-pkg $(B)/test.img repo/$(ARCH) $(subst $(B)/disk.img,$(B)/test.img,$(QEMU)) $(SCREEN) -display none -serial stdio
.PHONY: repo repo-arch repo-test pkg-gui-test
