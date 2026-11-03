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
SOURCES := src/kernel.c $(wildcard src/cpu/*.c src/driver/*.c src/stdlib/*.c src/filesystem/*.c)
ifneq ($(TEST_MODE),0)
SOURCES += tests/kernel_tests.c
endif
ifeq ($(TEST_MODE),3)
SOURCES += tests/keyboard_tests.c
endif
ASM_SOURCES := src/kernel-entrypoint.s src/cpu/intsetup.s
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
	qemu-system-i386 -boot d -drive file=$(DISK_IMAGE),format=raw,if=ide,index=0,media=disk -cdrom $(ISO)

debug: all
	@test -f "$(DISK_IMAGE)" || { echo 'Create a NEW image explicitly with make disk first.'; exit 1; }
	qemu-system-i386 -s -S -boot d -drive file=$(DISK_IMAGE),format=raw,if=ide,index=0,media=disk -cdrom $(ISO)

# Clean only generated build outputs. Persistent disks and test evidence survive.
clean:
	python3 tools/clean_build.py

inserter:
	@$(CC) -Wno-builtin-declaration-mismatch -g -I$(SOURCE_FOLDER) \
		$(SOURCE_FOLDER)/stdlib/string.c \
		$(SOURCE_FOLDER)/filesystem/ext2.c \
		$(SOURCE_FOLDER)/external/external-inserter.c \
		-o $(OUTPUT_FOLDER)/inserter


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

test: test-disk test-baseline test-host test-fs test-boot

-include $(OBJECTS:.o=.d)
