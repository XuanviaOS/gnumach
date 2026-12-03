#  Copyright (C) 2024 Free Software Foundation

# This program is free software ; you can redistribute it and/or modify
# it under the terms of the GNU General Public License as published by
# the Free Software Foundation ; either version 2 of the License, or
# (at your option) any later version.
#
# This program is distributed in the hope that it will be useful,
# but WITHOUT ANY WARRANTY ; without even the implied warranty of
# MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the
# GNU General Public License for more details.
#
# You should have received a copy of the GNU General Public License
# along with the program ; if not, write to the Free Software
# Foundation, Inc., 675 Mass Ave, Cambridge, MA 02139, USA.

#
# MIG stubs generation for user-space tests
#

MACH_TESTINSTALL = $(builddir)/tests/include-mach
MACH_TESTINCLUDE = $(MACH_TESTINSTALL)/$(includedir)

MIGCOMUSER = $(USER_MIG) -n -cc cat - /dev/null
MIG_OUTDIR = $(builddir)/tests/mig-out
MIG_CPPFLAGS = -x c -nostdinc -I$(MACH_TESTINCLUDE)

# FIXME: how can we reliably detect a change on any header and reinstall them?
$(MACH_TESTINSTALL):
	mkdir -p $@
	$(MAKE) install-data DESTDIR=$@

prepare-test: $(MACH_TESTINSTALL)
	@test -n "$(USER_MIG)" || { echo 'Set USER_MIG to a MIG for the test userspace ABI.' >&2; exit 1; }

$(MIG_OUTDIR):
	mkdir -p $@

define generate_mig_client
$(MACH_TESTINCLUDE)/$(1)/$(2).defs: $(MACH_TESTINSTALL)
$(MIG_OUTDIR)/$(2).user.c: prepare-test $(MIG_OUTDIR) $(MACH_TESTINCLUDE)/$(1)/$(2).defs
	$(USER_CPP) $(USER_CPPFLAGS) $(MIG_CPPFLAGS) 	\
		-o $(MIG_OUTDIR)/$(2).user.defs 	\
		$(MACH_TESTINCLUDE)/$(1)/$(2).defs
	$(MIGCOMUSER) $(MIGCOMFLAGS) $(MIGCOMUFLAGS)	\
		-user $(MIG_OUTDIR)/$(2).user.c		\
		-header $(MIG_OUTDIR)/$(2).user.h	\
		-list $(MIG_OUTDIR)/$(2).user.msgids	\
		< $(MIG_OUTDIR)/$(2).user.defs
endef

define generate_mig_server
$(MACH_TESTINCLUDE)/$(1)/$(2).defs: $(MACH_TESTINSTALL)
$(MIG_OUTDIR)/$(2).server.c: prepare-test $(MIG_OUTDIR) $(srcdir)/include/$(1)/$(2).defs
	$(USER_CPP) $(USER_CPPFLAGS) $(MIG_CPPFLAGS) 	\
		-o $(MIG_OUTDIR)/$(2).server.defs 	\
		$(srcdir)/include/$(1)/$(2).defs
	$(MIGCOMUSER) $(MIGCOMFLAGS) $(MIGCOMUFLAGS)	\
		-server $(MIG_OUTDIR)/$(2).server.c	\
		-header $(MIG_OUTDIR)/$(2).server.h	\
		-list $(MIG_OUTDIR)/$(2).server.msgids	\
		< $(MIG_OUTDIR)/$(2).server.defs
endef

# These are all the IPC implemented in the kernel, both as a server or as a client.
# Files are sorted as in
#   find builddir/tests/include-mach/ -name *.defs | grep -v types | sort
# eval->info for debug of generated rules
$(eval $(call generate_mig_client,device,device))
$(eval $(call generate_mig_client,device,device_reply))
$(eval $(call generate_mig_client,device,device_request))
$(eval $(call generate_mig_client,mach_debug,mach_debug))
# default_pager.defs?
$(eval $(call generate_mig_server,mach,exc))
# experimental.defs?
$(eval $(call generate_mig_client,mach,gnumach))
$(eval $(call generate_mig_client,mach,mach4))
$(eval $(call generate_mig_client,mach,mach))
$(eval $(call generate_mig_client,mach,mach_host))
$(eval $(call generate_mig_client,mach,mach_port))
# memory_object{_default}.defs?
# notify.defs?
$(eval $(call generate_mig_server,mach,task_notify))
if HOST_ix86
$(eval $(call generate_mig_client,mach/i386,mach_i386))
endif
if HOST_x86_64
$(eval $(call generate_mig_client,mach/x86_64,mach_i386))
endif
if HOST_aarch64
$(eval $(call generate_mig_client,mach/aarch64,mach_aarch64))
MACHINE_MIG_CC = $(MIG_OUTDIR)/mach_aarch64.user.c
TEST_MD_STRINGS = $(srcdir)/aarch64/aarch64/strings.c
else
if HOST_DIRECT_BOOT
MACHINE_MIG_CC =
TEST_MD_STRINGS = $(srcdir)/kern/generic_string.c
else
MACHINE_MIG_CC = $(MIG_OUTDIR)/mach_i386.user.c
TEST_MD_STRINGS = $(srcdir)/i386/i386/strings.c
endif
endif

# NOTE: keep in sync with the rules above
MIG_GEN_CC = \
	$(MIG_OUTDIR)/device.user.c \
	$(MIG_OUTDIR)/device_reply.user.c \
	$(MIG_OUTDIR)/device_request.user.c \
	$(MIG_OUTDIR)/mach_debug.user.c \
	$(MIG_OUTDIR)/exc.server.c \
	$(MIG_OUTDIR)/gnumach.user.c \
	$(MIG_OUTDIR)/mach4.user.c \
	$(MIG_OUTDIR)/mach.user.c \
	$(MIG_OUTDIR)/mach_host.user.c \
	$(MIG_OUTDIR)/mach_port.user.c \
	$(MIG_OUTDIR)/task_notify.server.c \
	$(MACHINE_MIG_CC)

#
# compilation of user space tests and utilities
#

TEST_START_MARKER = booting-start-of-test
TEST_SUCCESS_MARKER = gnumach-test-success-and-reboot
TEST_FAILURE_MARKER = gnumach-test-failure

TESTCFLAGS = -static -nostartfiles -nolibc \
	-ffreestanding \
	-I$(srcdir)/tests/include \
	-I$(MACH_TESTINCLUDE) \
	-I$(MIG_OUTDIR) \
	-ggdb3 \
	-DMIG_EOPNOTSUPP

if HOST_aarch64
TESTCFLAGS += -mno-outline-atomics
endif
if HOST_riscv64
TESTCFLAGS += $(RISCV_BASE_FLAGS)
endif
if HOST_loongarch64
TESTCFLAGS += $(LOONGARCH_ABI_FLAGS)
endif
if HOST_mips64el
TESTCFLAGS += $(MIPS_ABI_FLAGS) -mno-abicalls -G0 -fno-pic -fno-pie -no-pie -Wl,-e,_start
endif

# The smashing stack protector might be enabled by default, but might emit
# unsuitable code.
if disable_smashing_stack_protector
TESTCFLAGS += \
	-fno-stack-protector
endif

TESTSRC_TESTLIB= \
	$(srcdir)/tests/syscalls.S \
	$(srcdir)/tests/start.S \
	$(srcdir)/tests/testlib.c \
	$(srcdir)/tests/testlib_thread_start.c

SRC_TESTLIB= \
	$(TEST_MD_STRINGS) \
	$(srcdir)/kern/printf.c \
	$(srcdir)/kern/strings.c \
	$(srcdir)/util/atoi.c \
	$(TESTSRC_TESTLIB) \
	$(builddir)/tests/errlist.c \
	$(MIG_GEN_CC)

tests/errlist.c: $(addprefix $(srcdir)/include/mach/,message.h kern_return.h mig_errors.h)
	mkdir -p tests
	echo "/* autogenerated file */" >$@
	echo "#include <mach/message.h>" >>$@
	echo "#include <mach/kern_return.h>" >>$@
	echo "#include <mach/mig_errors.h>" >>$@
	echo "#include <testlib.h>" >>$@
	echo "#include <stddef.h>" >>$@
	echo "const char* TEST_SUCCESS_MARKER = \"$(TEST_SUCCESS_MARKER)\";" >>$@
	echo "const char* TEST_FAILURE_MARKER = \"$(TEST_FAILURE_MARKER)\";" >>$@
	echo "const char* e2s_gnumach(int err) { switch (err) {" >>$@
	grep "define[[:space:]]MIG" $(srcdir)/include/mach/mig_errors.h | \
		awk '{printf "  case %s: return \"%s\";\n", $$2, $$2}' >>$@
	grep "define[[:space:]]KERN" $(srcdir)/include/mach/kern_return.h | \
		awk '{printf "  case %s: return \"%s\";\n", $$2, $$2}' >>$@
	awk 'f;/MACH_MSG_SUCCESS/{f=1}' $(srcdir)/include/mach/message.h | \
		grep "define[[:space:]]MACH" | \
		awk '{printf "  case %s: return \"%s\";\n", $$2, $$2}' >>$@
	echo "  default: return NULL;"  >>$@
	echo "}}"  >>$@

tests/module-%: $(srcdir)/tests/test-%.c $(SRC_TESTLIB) $(MACH_TESTINSTALL)
	$(USER_CC) $(USER_CFLAGS) $(TESTCFLAGS) $< $(SRC_TESTLIB) -o $@

tests/module-mig-rpc: $(srcdir)/tests/test-mig-rpc.c $(srcdir)/tests/test-mig-rpc.defs \
		$(SRC_TESTLIB) $(MACH_TESTINSTALL) | $(MIG_OUTDIR)
	$(USER_CPP) $(USER_CPPFLAGS) $(MIG_CPPFLAGS) -o $(MIG_OUTDIR)/test-mig-rpc.in \
		$(srcdir)/tests/test-mig-rpc.defs
	$(MIGCOMUSER) $(MIGCOMFLAGS) $(MIGCOMUFLAGS) \
		-user $(MIG_OUTDIR)/test-mig-rpc.user.c -header $(MIG_OUTDIR)/test-mig-rpc.user.h \
		-server $(MIG_OUTDIR)/test-mig-rpc.server.c -sheader $(MIG_OUTDIR)/test-mig-rpc.server.h \
		< $(MIG_OUTDIR)/test-mig-rpc.in
	$(USER_CC) $(USER_CFLAGS) $(TESTCFLAGS) $< $(SRC_TESTLIB) \
		$(MIG_OUTDIR)/test-mig-rpc.user.c $(MIG_OUTDIR)/test-mig-rpc.server.c -o $@

#
# Avoid removal of module-% files after building the ISO file
#
.PRECIOUS: tests/module-%
.PRECIOUS: tests/test-%.iso

#
# packaging of qemu bootable image and test runner
#

XEN_BIN ?= /usr/share/xen/xen
GRUB_MKRESCUE ?= grub-mkrescue
GNUMACH_ARGS = console=com0
if HOST_aarch64
QEMU_OPTS = -machine virt,gic-version=2 -cpu cortex-a53 -m 1G -nographic -no-reboot -monitor none
QEMU_MODULE_ADDRESS = 0x42000000
else
if HOST_riscv64
QEMU_OPTS = -machine virt -m 1G -nographic -no-reboot -monitor none
QEMU_MODULE_ADDRESS = 0x84000000
else
if HOST_loongarch64
QEMU_OPTS = -machine virt -cpu la464 -m 1G -nographic -no-reboot -monitor none
else
if HOST_mips64el
QEMU_OPTS = -machine malta -cpu MIPS64R2-generic -m 256M -display none -monitor none -serial null -serial null -serial stdio -nic none -no-reboot
else
QEMU_X86_MEMORY ?= 2047
QEMU_OPTS = -m $(QEMU_X86_MEMORY) -nographic -no-reboot -monitor none -serial stdio -boot d
endif
endif
endif
endif
if HOST_INITRD_BOOT
QEMU_INITRD_BOOT = true
else
QEMU_INITRD_BOOT = false
endif
if HOST_FDT_BOOT
QEMU_FDT_BOOT = true
else
QEMU_FDT_BOOT = false
endif
if HOST_DIRECT_BOOT
TEST_BOOT_DEPENDENCIES = tests/module-% $(GNUMACH)
TEST_OUTPUT_START = Kernel command line
else
TEST_BOOT_DEPENDENCIES = tests/test-%.iso
TEST_OUTPUT_START = $(TEST_START_MARKER)
endif
QEMU_GDB_PORT ?= 1234

if PLATFORM_xen
PLATFORM_XEN = true
QEMU_BIN = qemu-system-x86_64
QEMU_OPTS += -cpu core2duo-v1
else
PLATFORM_XEN = false
if HOST_ix86
QEMU_BIN = qemu-system-i386
QEMU_OPTS += -cpu pentium3-v1
endif
if HOST_x86_64
QEMU_BIN = qemu-system-x86_64
QEMU_OPTS += -cpu core2duo-v1
endif
if HOST_aarch64
QEMU_BIN = qemu-system-aarch64
endif
if HOST_riscv64
QEMU_BIN = qemu-system-riscv64
endif
if HOST_loongarch64
QEMU_BIN = qemu-system-loongarch64
endif
if HOST_mips64el
QEMU_BIN = qemu-system-mips64el
endif
endif

if enable_smp
QEMU_SMP_CPUS ?= $(or $(MACH_TEST_CPUS),2)
else
QEMU_SMP_CPUS ?= 1
endif

if PLATFORM_xen
tests/test-%.iso: tests/module-% $(GNUMACH) $(srcdir)/tests/grub.cfg.xen.template
	rm -rf $(builddir)/tests/isofiles-$*
	mkdir -p $(builddir)/tests/isofiles-$*/boot/grub/
	< $(srcdir)/tests/grub.cfg.xen.template		\
		sed -e "s|BOOTMODULE|$(notdir $<)|g"		\
		    -e "s/GNUMACHARGS/$(GNUMACH_ARGS)/g"	\
		    -e "s/TEST_START_MARKER/$(TEST_START_MARKER)/g"	\
		>$(builddir)/tests/isofiles-$*/boot/grub/grub.cfg
	cp $(GNUMACH) $(builddir)/tests/isofiles-$*/boot/gnumach
	if [ -e "$(XEN_BIN)" ]; then cp $(XEN_BIN) $(builddir)/tests/isofiles-$*/boot/xen; fi
	cp $< $(builddir)/tests/isofiles-$*/boot/
	$(GRUB_MKRESCUE) -o $@ $(builddir)/tests/isofiles-$*
	rm -rf $(builddir)/tests/isofiles-$*
else
tests/test-%.iso: tests/module-% $(GNUMACH) $(srcdir)/tests/grub.cfg.single.template
	rm -rf $(builddir)/tests/isofiles-$*
	mkdir -p $(builddir)/tests/isofiles-$*/boot/grub/
	< $(srcdir)/tests/grub.cfg.single.template		\
		sed -e "s|BOOTMODULE|$(notdir $<)|g"		\
		    -e "s/GNUMACHARGS/$(GNUMACH_ARGS)/g"	\
		    -e "s/MODULEARGS/$(TEST_MODULE_ARGS)/g"	\
		    -e "s/TEST_START_MARKER/$(TEST_START_MARKER)/g"	\
		>$(builddir)/tests/isofiles-$*/boot/grub/grub.cfg
	cp $(GNUMACH) $(builddir)/tests/isofiles-$*/boot/gnumach
	cp $< $(builddir)/tests/isofiles-$*/boot/
	$(GRUB_MKRESCUE) -o $@ $(builddir)/tests/isofiles-$*
	rm -rf $(builddir)/tests/isofiles-$*
endif

tests/test-%: $(TEST_BOOT_DEPENDENCIES) $(srcdir)/tests/run-qemu.sh.template
	< $(srcdir)/tests/run-qemu.sh.template			\
		sed -e "s|TESTNAME|$(subst tests/test-,,$@)|g"	\
		    -e "s/QEMU_OPTS/$(QEMU_OPTS)/g"		\
		    -e "s/QEMU_BIN/$(QEMU_BIN)/g"			\
		    -e "s/QEMU_FDT_BOOT/$(QEMU_FDT_BOOT)/g"	\
		    -e "s/QEMU_INITRD_BOOT/$(QEMU_INITRD_BOOT)/g"	\
		    -e "s/QEMU_MODULE_ADDRESS/$(QEMU_MODULE_ADDRESS)/g"	\
	    -e "s/QEMU_DEFAULT_CPUS/$(QEMU_SMP_CPUS)/g"	\
	    -e "s|TEST_SOURCE_DIR|$(abs_srcdir)/tests|g"	\
		    -e "s|GNUMACH_IMAGE|$(GNUMACH)|g"		\
		    -e "s|XEN_BIN|$(XEN_BIN)|g"				\
		    -e "s/PLATFORM_XEN/$(PLATFORM_XEN)/g"		\
		    -e "s/TEST_OUTPUT_START/$(TEST_OUTPUT_START)/g"	\
		    -e "s/TEST_SUCCESS_MARKER/$(TEST_SUCCESS_MARKER)/g"	\
		    -e "s/TEST_FAILURE_MARKER/$(TEST_FAILURE_MARKER)/g"	\
		>$@
	chmod +x $@

clean-test-%:
	rm -f tests/test-$* tests/test-$*.iso tests/test-$*.log tests/test-$*.raw tests/test-$*.trs tests/module-$*


COMMON_USER_TESTS = \
	tests/test-hello \
	tests/test-mach_host \
	tests/test-gsync \
	tests/test-machmsg \
	tests/test-mig-rpc \
	tests/test-mach_port \
	tests/test-vm \
	tests/test-task \
	tests/test-syscalls \
	tests/test-threads \
	tests/test-thread-state

FP_USER_TESTS = \
	tests/test-thread-state-fp

USER_TESTS = $(COMMON_USER_TESTS) $(FP_USER_TESTS)
if enable_smp
tests/module-smp-default: tests/module-smp
	cp $< $@
endif
if PLATFORM_at
if enable_smp
USER_TESTS += tests/test-smp tests/test-smp-default
tests/test-smp.iso tests/test-smp-default.iso: tests/smp-cpus
tests/smp-cpus: force-smp-cpus
	$(AM_V_GEN)printf '%s\n' '$(QEMU_SMP_CPUS)' > $@.tmp
	$(AM_V_at)if cmp -s $@.tmp $@; then rm $@.tmp; else mv $@.tmp $@; fi
.PHONY: force-smp-cpus
force-smp-cpus:
tests/test-smp.iso: TEST_MODULE_ARGS = $(QEMU_SMP_CPUS)
tests/test-smp-default.iso: TEST_MODULE_ARGS = $(QEMU_SMP_CPUS) default
tests/test-smp-default.iso: GNUMACH_ARGS += mach-smp=default
endif
endif
if HOST_INITRD_BOOT
if enable_smp
USER_TESTS += tests/test-smp tests/test-smp-default
endif
USER_TESTS += tests/test-initrd tests/test-virtio-blk
endif
if HOST_mips64el
QEMU_BOOT_PREFIX = mach-cpus=$(QEMU_SMP_CPUS)
endif

USER_TESTS_CLEAN = $(subst tests/,clean-,$(USER_TESTS))

#
# helpers for interactive test run and debug
#

run-%: tests/test-%
	$^

# don't reuse the launcher script as the timeout would kill the debug session
if HOST_INITRD_BOOT
debug-%: tests/module-% $(GNUMACH)
	$(QEMU_BIN) $(QEMU_OPTS) -smp $(QEMU_SMP_CPUS) -kernel $(GNUMACH) -initrd $< \
		-append '$(if $(QEMU_BOOT_PREFIX),$(QEMU_BOOT_PREFIX) )mach-module=$(notdir $<) $${host-port} $${device-port} $$(task-create) $$(task-resume)$(if $(filter smp,$*), $(QEMU_SMP_CPUS))' \
		-gdb tcp::$(QEMU_GDB_PORT) -S
else
if HOST_FDT_BOOT
debug-%: tests/module-% $(GNUMACH)
	$(QEMU_BIN) $(QEMU_OPTS) -smp $(QEMU_SMP_CPUS) -kernel $(GNUMACH) \
		-device 'guest-loader,addr=$(QEMU_MODULE_ADDRESS),kernel=$<,bootargs=$< $${host-port} $${device-port} $$(task-create) $$(task-resume)' \
		-gdb tcp::$(QEMU_GDB_PORT) -S
else
debug-%: tests/test-%.iso
	$(QEMU_BIN) $(QEMU_OPTS) -smp $(QEMU_SMP_CPUS) -cdrom $< -gdb tcp::$(QEMU_GDB_PORT) -S \
		| sed -n "/$(TEST_START_MARKER)/"',$$p'
endif
endif
