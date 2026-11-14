# IF2130 i386 kernel. Image creation is explicit and never part of run/build.
ASM := nasm
LIN := ld
CC := gcc
SOURCE_FOLDER := src
OUTPUT_FOLDER := bin
ISO_NAME := OS2025
DISK_NAME := storage
DISK_IMAGE ?= $(OUTPUT_FOLDER)/$(DISK_NAME).bin
TEST_MODE ?= 0
SWAP_IMAGE ?=
QEMU_MEMORY ?= 64M
SWAP_DRIVE = $(if $(strip $(SWAP_IMAGE)),-drive file=$(SWAP_IMAGE)$(comma)format=raw$(comma)if=ide$(comma)index=1$(comma)media=disk,)
comma := ,
BUILD_DIR := $(if $(filter 0,$(TEST_MODE)),$(OUTPUT_FOLDER),$(OUTPUT_FOLDER)/test-$(TEST_MODE))
OBJ_DIR := $(BUILD_DIR)/obj
KERNEL := $(BUILD_DIR)/kernel
ISO := $(BUILD_DIR)/$(ISO_NAME).iso

CFLAGS := -std=gnu11 -m32 -g -O2 -Wall -Wextra -Werror -ffreestanding \
          -fshort-wchar -fno-builtin -fno-stack-protector -fno-pie \
          -fno-asynchronous-unwind-tables -mno-sse -mno-mmx \
          -MMD -MP -Isrc -DKERNEL_TEST_MODE=$(TEST_MODE)
AFLAGS := -f elf32 -g -F dwarf
LFLAGS := -T src/linker.ld -melf_i386
SOURCES := src/kernel.c $(wildcard src/cpu/*.c src/driver/*.c src/stdlib/*.c src/filesystem/*.c src/memory/*.c src/process/*.c src/scheduler/*.c)
TEST_SOURCES_1 := tests/kernel/disk.c
TEST_SOURCES_2 := tests/kernel/filesystem.c
TEST_SOURCES_4 := tests/kernel/paging.c
TEST_SOURCES_3 := tests/kernel/baseline.c tests/kernel/keyboard.c
SOURCES += $(TEST_SOURCES_$(TEST_MODE))
ASM_SOURCES := src/kernel-entrypoint.s src/cpu/intsetup.s $(wildcard src/scheduler/*.s)
OBJECTS := $(patsubst %.c,$(OBJ_DIR)/%.o,$(SOURCES)) $(patsubst %.s,$(OBJ_DIR)/%.o,$(ASM_SOURCES))

.PHONY: all build kernel iso run debug disk clean test-disk test-baseline test-fs test-host test-boot test
all: build
build: iso
kernel: $(KERNEL)
iso: $(ISO)

$(OBJ_DIR)/%.o: %.c Makefile
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

$(OBJ_DIR)/%.o: %.s Makefile
	@mkdir -p $(dir $@)
	$(ASM) $(AFLAGS) $< -o $@

$(KERNEL): $(OBJECTS) src/linker.ld
	$(LIN) $(LFLAGS) $(OBJECTS) -o $@

$(ISO): $(KERNEL) src/menu.lst other/grub1
	@mkdir -p $(BUILD_DIR)/iso-stage/boot/grub
	cp $(KERNEL) $(BUILD_DIR)/iso-stage/boot/kernel
	cp src/menu.lst other/grub1 $(BUILD_DIR)/iso-stage/boot/grub/
	genisoimage -quiet -R -b boot/grub/grub1 -no-emul-boot -boot-load-size 4 \
		-boot-info-table -o $@ $(BUILD_DIR)/iso-stage

disk:
	python3 tools/create_disk.py "$(DISK_IMAGE)"

run: all
	@test -f "$(DISK_IMAGE)" || { echo 'Create a NEW image explicitly with make disk first.'; exit 1; }
	qemu-system-i386 -m $(QEMU_MEMORY) $(SWAP_DRIVE) -boot d -drive file=$(DISK_IMAGE),format=raw,if=ide,index=0,media=disk -cdrom $(ISO)

debug: all
	@test -f "$(DISK_IMAGE)" || { echo 'Create a NEW image explicitly with make disk first.'; exit 1; }
	qemu-system-i386 -m $(QEMU_MEMORY) $(SWAP_DRIVE) -s -S -boot d -drive file=$(DISK_IMAGE),format=raw,if=ide,index=0,media=disk -cdrom $(ISO)

# Clean only generated build outputs. Persistent disks and test evidence survive.
clean:
	python3 tools/clean_build.py

HOST_CFLAGS := -std=gnu11 -g -O2 -Wall -Wextra -Werror -Isrc
.PHONY: inserter
inserter: $(OUTPUT_FOLDER)/inserter
$(OUTPUT_FOLDER)/host-ext2.o: src/filesystem/ext2.c src/header/filesystem/ext2.h Makefile
	@mkdir -p $(OUTPUT_FOLDER)
	$(CC) $(HOST_CFLAGS) -MMD -MP -Dread=ext2_read -Dwrite=ext2_write -Ddelete=ext2_delete -c $< -o $@
$(OUTPUT_FOLDER)/inserter: src/external/external-inserter.c $(OUTPUT_FOLDER)/host-ext2.o
	$(CC) $(HOST_CFLAGS) $^ -o $@


test-disk:
	$(MAKE) TEST_MODE=1 iso
	python3 tests/run_qemu_tests.py --mode disk

test-baseline:
	$(MAKE) TEST_MODE=3 iso
	python3 tests/run_qemu_tests.py --mode baseline

test-fs:
	$(MAKE) TEST_MODE=2 iso
	python3 tests/run_qemu_tests.py --mode filesystem

test-host:
	python3 tests/run_host_tests.py

test-boot: iso
	python3 tests/run_boot_test.py

test: test-disk test-baseline test-host test-fs test-boot test-paging test-inserter test-user test-clock

-include $(OBJECTS:.o=.d)

USER_DIR := $(OUTPUT_FOLDER)/user
USER_CFLAGS := $(filter-out -DKERNEL_TEST_MODE=%,$(CFLAGS)) -DUSER_PROGRAM
USER_OBJECTS := $(USER_DIR)/shell.o $(USER_DIR)/string.o $(USER_DIR)/crt0.o
.PHONY: user insert-shell insert-clock
user: $(OUTPUT_FOLDER)/shell $(OUTPUT_FOLDER)/clock
all: user
$(USER_DIR)/shell.o: src/user/shell.c src/header/user/syscall.h src/header/filesystem/ext2.h Makefile
	@mkdir -p $(USER_DIR)
	$(CC) $(USER_CFLAGS) -c $< -o $@
$(USER_DIR)/string.o: src/stdlib/string.c Makefile
	@mkdir -p $(USER_DIR)
	$(CC) $(USER_CFLAGS) -c $< -o $@
$(USER_DIR)/crt0.o: src/user/crt0.s Makefile
	@mkdir -p $(USER_DIR)
	$(ASM) $(AFLAGS) $< -o $@
$(OUTPUT_FOLDER)/shell.elf: $(USER_OBJECTS) src/user/linker.ld
	$(LIN) -melf_i386 -T src/user/linker.ld $(USER_OBJECTS) -o $@
$(OUTPUT_FOLDER)/shell: $(OUTPUT_FOLDER)/shell.elf
	objcopy -O binary $< $@
$(USER_DIR)/clock.o: src/user/clock.c src/header/user/syscall.h Makefile
	@mkdir -p $(USER_DIR)
	$(CC) $(USER_CFLAGS) -c $< -o $@
$(OUTPUT_FOLDER)/clock.elf: $(USER_DIR)/clock.o $(USER_DIR)/crt0.o src/user/linker.ld
	$(LIN) -melf_i386 -T src/user/linker.ld $(filter %.o,$^) -o $@
$(OUTPUT_FOLDER)/clock: $(OUTPUT_FOLDER)/clock.elf
	objcopy -O binary $< $@
insert-shell: user inserter
	$(OUTPUT_FOLDER)/inserter -f $(OUTPUT_FOLDER)/shell 1 "$(DISK_IMAGE)"
insert-clock: user inserter
	$(OUTPUT_FOLDER)/inserter -f $(OUTPUT_FOLDER)/clock 1 "$(DISK_IMAGE)"

.PHONY: test-paging
test-paging:
	$(MAKE) TEST_MODE=4 iso
	python3 -B tests/run_qemu_tests.py --mode paging --timeout 180

.PHONY: test-user-probes test-user test-inserter
test-user-probes: $(OUTPUT_FOLDER)/probe $(OUTPUT_FOLDER)/protect-memory $(OUTPUT_FOLDER)/protect-io
$(USER_DIR)/probe.o: tests/user/probe.c Makefile
	@mkdir -p $(USER_DIR)
	$(CC) $(USER_CFLAGS) -DPROBE_ATTACK=0 -c $< -o $@
$(USER_DIR)/protect-memory.o: tests/user/probe.c Makefile
	@mkdir -p $(USER_DIR)
	$(CC) $(USER_CFLAGS) -DPROBE_ATTACK=1 -c $< -o $@
$(USER_DIR)/protect-io.o: tests/user/probe.c Makefile
	@mkdir -p $(USER_DIR)
	$(CC) $(USER_CFLAGS) -DPROBE_ATTACK=2 -c $< -o $@
$(OUTPUT_FOLDER)/probe $(OUTPUT_FOLDER)/protect-memory $(OUTPUT_FOLDER)/protect-io: $(OUTPUT_FOLDER)/%: $(USER_DIR)/%.o $(USER_DIR)/string.o $(USER_DIR)/crt0.o src/user/linker.ld
	$(LIN) -melf_i386 -T src/user/linker.ld $(filter %.o,$^) -o $@.elf
	objcopy -O binary $@.elf $@
test-user: all inserter test-user-probes
	python3 -B tests/run_user_tests.py

.PHONY: test-clock
test-clock: all inserter
	python3 -B tests/run_clock_tests.py

test-inserter: inserter
	python3 -B tests/run_inserter_tests.py
-include $(USER_OBJECTS:.o=.d) $(USER_DIR)/clock.d $(USER_DIR)/probe.d $(USER_DIR)/protect-memory.d $(USER_DIR)/protect-io.d $(OUTPUT_FOLDER)/host-ext2.d

.PHONY: swap
swap:
	@test -n "$(SWAP_IMAGE)" || { echo 'Specify a NEW SWAP_IMAGE path explicitly.'; exit 1; }
	python3 -B tools/create_disk.py "$(SWAP_IMAGE)" 32M

.PHONY: test-tools
test-tools:
	python3 -B tests/run_tools_tests.py
test: test-tools
