# IF2130 MariOS_kirisame
# Custom 64 MiB MariFS + B+ Tree, Bochs VBE 640x480x32bpp, MXEF, Heap,
# Window Compositor, PC Speaker, SB16 PCM Audio, PS/2 Mouse, RTL8139 UDP, Bad Apple, DOOM 1993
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
QEMU_NET ?= -nic user,model=rtl8139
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

KERNEL_FS_SOURCES := src/filesystem/marifs.c src/filesystem/marifs_btree.c
SOURCES := src/kernel.c \
           $(wildcard src/cpu/*.c src/driver/*.c src/stdlib/*.c src/memory/*.c src/process/*.c src/scheduler/*.c src/net/*.c) \
           $(KERNEL_FS_SOURCES)
ASM_SOURCES := src/kernel-entrypoint.s src/cpu/intsetup.s src/cpu/context-switch.s
OBJECTS := $(patsubst %.c,$(OBJ_DIR)/%.o,$(SOURCES)) $(patsubst %.s,$(OBJ_DIR)/%.o,$(ASM_SOURCES))

USER_DIR := $(OUTPUT_FOLDER)/user
USER_CFLAGS := $(filter-out -DKERNEL_TEST_MODE=%,$(CFLAGS)) -DUSER_PROGRAM
USER_COMMON := $(USER_DIR)/string.o $(USER_DIR)/crt0.o $(USER_DIR)/userlib.o

CMD_NAMES := ls cat mkdir cp rm mv find grep echo ps kill \
             fsinfo heapinfo rotest shutdown reboot beep \
             netinfo udp winclock sysmon paint marisa
CMD_BINS  := $(addprefix $(OUTPUT_FOLDER)/cmd/,$(CMD_NAMES))
APP_BINS  := $(OUTPUT_FOLDER)/shell $(OUTPUT_FOLDER)/clock $(OUTPUT_FOLDER)/hello \
             $(OUTPUT_FOLDER)/pacman $(OUTPUT_FOLDER)/doom $(OUTPUT_FOLDER)/badapple

.PHONY: all build kernel iso run run-gtk run-nosound run-audio debug disk clean inserter user assets populate-disk
all: build user inserter assets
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
		-A os -input-charset utf8 -boot-info-table -o $@ $(BUILD_DIR)/iso-stage

disk:
	python3 tools/create_disk.py "$(DISK_IMAGE)" 64M

assets: $(OUTPUT_FOLDER)/marisa.bg $(OUTPUT_FOLDER)/waifu2.bg $(OUTPUT_FOLDER)/badapple.vid

$(OUTPUT_FOLDER)/marisa.bg $(OUTPUT_FOLDER)/waifu2.bg: tools/make_assets.py assets/marisa.jpg assets/mascot.jpg
	python3 tools/make_assets.py

$(OUTPUT_FOLDER)/badapple.vid: tools/make_badapple.py assets/badapple.mp4 assets/badapple.m4a
	python3 tools/make_badapple.py assets/badapple.mp4 assets/badapple.m4a $(OUTPUT_FOLDER)/badapple.vid

# Host MariFS + B+ Tree Inserter
HOST_CFLAGS := -std=gnu11 -g -O2 -Wall -Wextra -Werror -Isrc -DMARIFS_HOST_BUILD
inserter: $(OUTPUT_FOLDER)/inserter
$(OUTPUT_FOLDER)/host-marifs.o: src/filesystem/marifs.c src/header/filesystem/marifs.h Makefile
	@mkdir -p $(OUTPUT_FOLDER)
	$(CC) $(HOST_CFLAGS) -c $< -o $@
$(OUTPUT_FOLDER)/host-btree.o: src/filesystem/marifs_btree.c src/header/filesystem/marifs_btree.h Makefile
	@mkdir -p $(OUTPUT_FOLDER)
	$(CC) $(HOST_CFLAGS) -c $< -o $@
$(OUTPUT_FOLDER)/inserter: src/external/external-inserter.c $(OUTPUT_FOLDER)/host-marifs.o $(OUTPUT_FOLDER)/host-btree.o
	$(CC) $(HOST_CFLAGS) $^ -o $@

# User Runtime Library + crt0.o
$(USER_DIR)/string.o: src/stdlib/string.c Makefile
	@mkdir -p $(USER_DIR)
	$(CC) $(USER_CFLAGS) -c $< -o $@
$(USER_DIR)/userlib.o: src/user/lib/userlib.c src/user/lib/userlib.h src/header/user/syscall.h Makefile
	@mkdir -p $(USER_DIR)
	$(CC) $(USER_CFLAGS) -c $< -o $@
$(USER_DIR)/crt0.o: src/user/crt0.s Makefile
	@mkdir -p $(USER_DIR)
	$(ASM) $(AFLAGS) $< -o $@

# Top-level User Apps (MXEF format!)
$(USER_DIR)/%.o: src/user/%.c src/header/user/syscall.h src/user/lib/userlib.h Makefile
	@mkdir -p $(USER_DIR)
	$(CC) $(USER_CFLAGS) -c $< -o $@

$(OUTPUT_FOLDER)/shell.elf $(OUTPUT_FOLDER)/clock.elf $(OUTPUT_FOLDER)/hello.elf $(OUTPUT_FOLDER)/pacman.elf $(OUTPUT_FOLDER)/badapple.elf: $(OUTPUT_FOLDER)/%.elf: $(USER_DIR)/%.o $(USER_COMMON) src/user/linker.ld
	$(LIN) -melf_i386 -T src/user/linker.ld $(filter %.o,$^) -o $@

$(OUTPUT_FOLDER)/shell $(OUTPUT_FOLDER)/clock $(OUTPUT_FOLDER)/hello $(OUTPUT_FOLDER)/pacman $(OUTPUT_FOLDER)/badapple: $(OUTPUT_FOLDER)/%: $(OUTPUT_FOLDER)/%.elf tools/pack_mxef.py
	python3 tools/pack_mxef.py $< $@

# Standalone /bin/ Shell Commands (MXEF format!)
$(USER_DIR)/cmd/%.o: src/user/cmd/%.c src/header/user/syscall.h src/user/lib/userlib.h Makefile
	@mkdir -p $(USER_DIR)/cmd
	$(CC) $(USER_CFLAGS) -c $< -o $@

$(OUTPUT_FOLDER)/cmd/%.elf: $(USER_DIR)/cmd/%.o $(USER_COMMON) src/user/linker.ld
	@mkdir -p $(OUTPUT_FOLDER)/cmd
	$(LIN) -melf_i386 -T src/user/linker.ld $(filter %.o,$^) -o $@

$(OUTPUT_FOLDER)/cmd/%: $(OUTPUT_FOLDER)/cmd/%.elf tools/pack_mxef.py
	python3 tools/pack_mxef.py $< $@

# Real 1993 DOOM (MXEF format, reads /doom1.wad directly from MariFS!)
DOOM_DIR := $(USER_DIR)/doom
DOOM_SOURCES := $(sort $(wildcard src/user/doom/*.c))
DOOM_OBJECTS := $(patsubst src/user/doom/%.c,$(DOOM_DIR)/%.o,$(DOOM_SOURCES))
GCC_INC32 := $(shell $(CC) -m32 -print-file-name=include)
DOOM_CFLAGS := -std=gnu11 -m32 -O2 -ffreestanding -nostdinc -fshort-wchar -fno-builtin \
               -fno-stack-protector -fno-pie -fno-asynchronous-unwind-tables \
               -mno-sse -mno-mmx -w -Isrc/user/doom/include -isystem $(GCC_INC32) -Isrc/user/doom -Isrc \
               -DUSER_PROGRAM -D__MARIOS__ -DCMAP256 -DDOOMGENERIC_RESX=320 -DDOOMGENERIC_RESY=200 \
               -DNORMALUNIX -DLINUX

$(DOOM_DIR)/%.o: src/user/doom/%.c Makefile
	@mkdir -p $(DOOM_DIR)
	$(CC) $(DOOM_CFLAGS) -c $< -o $@

$(OUTPUT_FOLDER)/doom.elf: $(DOOM_OBJECTS) $(USER_DIR)/string.o $(USER_DIR)/crt0.o src/user/linker.ld
	$(LIN) -melf_i386 -T src/user/linker.ld $(DOOM_OBJECTS) $(USER_DIR)/string.o $(USER_DIR)/crt0.o -o $@

$(OUTPUT_FOLDER)/doom: $(OUTPUT_FOLDER)/doom.elf tools/pack_mxef.py
	python3 tools/pack_mxef.py $< $@

user: $(APP_BINS) $(CMD_BINS)

# Populate a 64 MiB MariFS image with shell, /bin/*, wallpapers, Bad Apple (640x480+PCM), DOOM WAD, demo script
populate-disk: user inserter assets
	@test -f "$(DISK_IMAGE)" || python3 tools/create_disk.py "$(DISK_IMAGE)" 64M
	$(OUTPUT_FOLDER)/inserter -f $(OUTPUT_FOLDER)/shell / "$(DISK_IMAGE)"
	$(OUTPUT_FOLDER)/inserter -f $(OUTPUT_FOLDER)/marisa.bg / "$(DISK_IMAGE)"
	$(OUTPUT_FOLDER)/inserter -f $(OUTPUT_FOLDER)/waifu2.bg / "$(DISK_IMAGE)"
	$(OUTPUT_FOLDER)/inserter -f $(OUTPUT_FOLDER)/badapple.vid / "$(DISK_IMAGE)"
	@if [ -f "assets/doom1.wad" ]; then $(OUTPUT_FOLDER)/inserter -f assets/doom1.wad / "$(DISK_IMAGE)"; \
	elif [ -f "$(OUTPUT_FOLDER)/doom1.wad" ]; then $(OUTPUT_FOLDER)/inserter -f $(OUTPUT_FOLDER)/doom1.wad / "$(DISK_IMAGE)"; fi
	$(OUTPUT_FOLDER)/inserter -f tools/demo.sh /etc "$(DISK_IMAGE)"
	@for app in clock hello pacman doom badapple; do \
		$(OUTPUT_FOLDER)/inserter -f $(OUTPUT_FOLDER)/$$app /bin "$(DISK_IMAGE)" || exit 1; \
	done
	@for cmd in $(CMD_NAMES); do \
		$(OUTPUT_FOLDER)/inserter -f $(OUTPUT_FOLDER)/cmd/$$cmd /bin "$(DISK_IMAGE)" || exit 1; \
	done

# Default run: Bochs VBE 640x480 + PS/2 Mouse + RTL8139 NIC + SB16 Audio (PulseAudio)
# Under WSLg/Linux, GTK3 on Wayland stalls video repaints when no keys are pressed (blackscreen until keypress).
# Using SDL2 over X11 software rendering (or GDK_BACKEND=x11 via `make run-gtk`) guarantees smooth 60Hz video repaints!
QEMU_ENV     ?= $(if $(DISPLAY),SDL_VIDEODRIVER=x11 SDL_RENDER_DRIVER=software GDK_BACKEND=x11 LIBGL_ALWAYS_SOFTWARE=1,)
QEMU_DISPLAY ?= -display sdl,gl=off
QEMU_AUDIO   ?= -audiodev pa,id=snd0,timer-period=20000,out.latency=60000,out.buffer-length=150000 -device sb16,audiodev=snd0

run: all
	@test -f "$(DISK_IMAGE)" || { echo 'Create and populate a 64 MiB MariFS image with: make populate-disk'; exit 1; }
	$(QEMU_ENV) qemu-system-i386 -m $(QEMU_MEMORY) -vga std $(QEMU_DISPLAY) $(QEMU_NET) $(QEMU_AUDIO) $(SWAP_DRIVE) -boot d \
		-drive file=$(DISK_IMAGE),format=raw,if=ide,index=0,media=disk -cdrom $(ISO)

# Alternative GTK3 forced onto X11 (bypassing WSLg Wayland frame-clock stall)
run-gtk: all
	@test -f "$(DISK_IMAGE)" || { echo 'Create and populate a 64 MiB MariFS image with: make populate-disk'; exit 1; }
	GDK_BACKEND=x11 LIBGL_ALWAYS_SOFTWARE=1 qemu-system-i386 -m $(QEMU_MEMORY) -vga std -display gtk,gl=off $(QEMU_NET) $(QEMU_AUDIO) $(SWAP_DRIVE) -boot d \
		-drive file=$(DISK_IMAGE),format=raw,if=ide,index=0,media=disk -cdrom $(ISO)

# Fallback without host audio if running on a headless/audio-less machine
run-nosound: all
	@test -f "$(DISK_IMAGE)" || { echo 'Create and populate a 64 MiB MariFS image with: make populate-disk'; exit 1; }
	$(QEMU_ENV) qemu-system-i386 -m $(QEMU_MEMORY) -vga std $(QEMU_DISPLAY) $(QEMU_NET) $(SWAP_DRIVE) -boot d \
		-drive file=$(DISK_IMAGE),format=raw,if=ide,index=0,media=disk -cdrom $(ISO)

# Optional PulseAudio + SB16 + PC Speaker target
run-audio: all
	@test -f "$(DISK_IMAGE)" || { echo 'Create and populate a 64 MiB MariFS image with: make populate-disk'; exit 1; }
	$(QEMU_ENV) qemu-system-i386 -m $(QEMU_MEMORY) -vga std $(QEMU_DISPLAY) $(QEMU_NET) $(QEMU_AUDIO) -machine pcspk-audiodev=snd0 \
		$(SWAP_DRIVE) -boot d -drive file=$(DISK_IMAGE),format=raw,if=ide,index=0,media=disk -cdrom $(ISO)

debug: all
	@test -f "$(DISK_IMAGE)" || { echo 'Create and populate a 64 MiB MariFS image with: make populate-disk'; exit 1; }
	qemu-system-i386 -m $(QEMU_MEMORY) -vga std $(QEMU_NET) $(SWAP_DRIVE) -s -S -boot d \
		-drive file=$(DISK_IMAGE),format=raw,if=ide,index=0,media=disk -cdrom $(ISO)

clean:
	python3 tools/clean_build.py

-include $(OBJECTS:.o=.d)
