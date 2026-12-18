# tests/qemu/Makefile - bare-metal hardware-core tests under QEMU
#
# Each test is   build/<name>.elf = harness + listed core sources + test_<name>.c
# Add a test by creating tests/qemu/test_<name>.c and a tests/qemu/<name>.mk
# fragment defining:
#   TEST_<name>_SRCS := ../../common/hwcore/foo_core.c ...
#   TEST_<name>_QEMU := -device qemu-xhci ...     (extra QEMU args)
# then:  make -C tests/qemu run-<name>     (or 'make -C tests/qemu check' for all)

CC      := gcc
CFLAGS  := -m32 -march=i686 -O2 -g -std=gnu99 -ffreestanding -fno-pic -fno-pie \
           -fno-stack-protector -fno-builtin -nostdinc \
           -isystem $(shell $(CC) -m32 -print-file-name=include) \
           -Wall -Wextra -Wno-unused-parameter -I. -I../../common/hwcore
LDFLAGS := -m32 -nostdlib -static -no-pie -Wl,--build-id=none -T linker.ld

QEMU      := qemu-system-i386
QEMU_BASE := -machine q35 -m 256M -display none -monitor none -no-reboot \
             -device isa-debug-exit,iobase=0xf4,iosize=0x04
TIMEOUT   := 120

HARNESS := boot.S libk.c osal_harness.c

-include $(wildcard *.mk)

TESTS := $(patsubst test_%.c,%,$(wildcard test_*.c))

.PHONY: all check clean

all: $(addprefix build/,$(addsuffix .elf,$(TESTS)))

build/%.elf: test_%.c $(HARNESS) linker.ld Makefile $(wildcard *.mk) $(wildcard ../../common/hwcore/*.[ch]) $(wildcard *.h)
	@mkdir -p build
	$(CC) $(CFLAGS) $(TEST_$*_CFLAGS) $(LDFLAGS) -o $@ $(HARNESS) $(TEST_$*_SRCS) $<

# QEMU's isa-debug-exit yields status (code<<1)|1: PASS (0x10) -> 33, FAIL (0x11) -> 35
run-%: build/%.elf
	@echo "=== QEMU test: $* ==="
	@rm -f build/$*.log
	@timeout $(TIMEOUT) $(QEMU) $(QEMU_BASE) -serial file:build/$*.log $(TEST_$*_QEMU) -kernel $< </dev/null; \
	 rc=$$?; [ -f build/$*.log ] && tr -d '\r' < build/$*.log; \
	 if [ $$rc -eq 33 ] && [ -f build/$*.log ] && grep -q "^TEST PASS: $*" build/$*.log; then echo "=== $*: PASS ==="; exit 0; \
	 else echo "=== $*: FAIL (qemu rc=$$rc) ==="; exit 1; fi

check: $(addprefix run-,$(TESTS))

clean:
	rm -rf build
