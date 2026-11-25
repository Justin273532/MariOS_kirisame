#include <stdbool.h>
#include "header/memory/paging.h"
#include "header/memory/kheap.h"
#include "header/user/syscall.h"
#include "header/cpu/gdt.h"
#include "header/kernel-entrypoint.h"
#include "header/cpu/idt.h"
#include "header/cpu/interrupt.h"
#include "header/driver/framebuffer.h"
#include "header/driver/vbe.h"
#include "header/driver/compositor.h"
#include "header/driver/keyboard.h"
#include "header/driver/mouse.h"
#include "header/driver/sb16.h"
#include "header/filesystem/marifs.h"
#include "header/net/net.h"
#if KERNEL_TEST_MODE > 0
extern void kernel_test_run(void);
#endif

/*
 * kernel_setup: Main C entry point called by `higher_half` in kernel-entrypoint.s.
 * Initializes physical/virtual memory (paging + kernel heap), CPU tables (GDT,
 * TSS, PIC, IDT), hardware drivers (framebuffer, keyboard, MariFS, VBE, mouse,
 * SB16, RTL8139), and launches the Ring-3 init `shell` process. If the shell
 * cannot be launched (or in test mode), falls back to a simple echo loop.
 */
void kernel_setup(uint32_t multiboot_info) {
    const uint32_t *info = (const uint32_t *)(KERNEL_VIRTUAL_BASE + multiboot_info);
    uint32_t memory_kib = (info[0] & 1) ? info[2] : 7u * 1024;
    if (memory_kib > (SYSTEM_MEMORY_MB << 10) - 1024) memory_kib = (SYSTEM_MEMORY_MB << 10) - 1024;
    uint32_t memory_bytes = (memory_kib + 1024) * 1024;
    paging_initialize(memory_bytes);
    kheap_init();
    load_gdt(&_gdt_gdtr);
    gdt_install_tss();
    set_tss_kernel_current_stack();
    set_tss_register();
    pic_remap();
    initialize_idt();
    activate_keyboard_interrupt();
    framebuffer_clear();
    framebuffer_set_cursor(0, 0);
    keyboard_state_activate();

#if KERNEL_TEST_MODE > 0
    kernel_test_run();
#else
    /* Initialize custom 64 MiB MariFS + B+ Tree index */
    marifs_initialize();

    /* Initialize Bochs VBE 640x480x32bpp pixel display + Marisa Waifu wallpaper & boot animation */
    if (vbe_init()) {
        compositor_init();
        if (marifs_is_ready()) {
            if (!vbe_load_wallpaper_from_fs("marisa.bg"))
                (void)vbe_load_wallpaper_from_fs("waifu2.bg");
        }
        vbe_play_boot_animation();
    }

    /* Initialize PS/2 Mouse (IRQ12), Sound Blaster 16 PCM Audio (IRQ5), and RTL8139 NIC */
    mouse_init();
    (void)sb16_init();
    net_init();

    if (marifs_is_ready())
        (void)user_launch_shell();
#endif

    uint32_t row = 0, col = 0;
    while (true) {
        struct KeyboardEvent event;
        if (!keyboard_read_event(&event) || !event.pressed || !event.has_character)
            continue;
        char c = (char)event.character;
        if (c == '\n') {
            ++row;
            col = 0;
        } else if (c == '\b') {
            if (col != 0) framebuffer_write((uint8_t)row, (uint8_t)--col, ' ', 0xF, 0);
        } else {
            if (col == FRAMEBUFFER_WIDTH) { ++row; col = 0; }
            if (row < FRAMEBUFFER_HEIGHT) framebuffer_write((uint8_t)row, (uint8_t)col++, c, 0xF, 0);
        }
        while (row >= FRAMEBUFFER_HEIGHT) {
            volatile uint16_t *video = (volatile uint16_t *)FRAMEBUFFER_MEMORY_OFFSET;
            for (uint32_t i = 0; i < (FRAMEBUFFER_HEIGHT - 1) * FRAMEBUFFER_WIDTH; ++i)
                video[i] = video[i + FRAMEBUFFER_WIDTH];
            for (uint32_t i = (FRAMEBUFFER_HEIGHT - 1) * FRAMEBUFFER_WIDTH;
                 i < FRAMEBUFFER_HEIGHT * FRAMEBUFFER_WIDTH; ++i)
                video[i] = 0x0700;
            --row;
        }
        framebuffer_set_cursor((uint8_t)row, (uint8_t)(col < FRAMEBUFFER_WIDTH ? col : FRAMEBUFFER_WIDTH - 1));
    }
}
