#include <stdbool.h>
#include "header/memory/paging.h"
#include "header/user/syscall.h"
#include "header/cpu/gdt.h"
#include "header/kernel-entrypoint.h"
#include "header/cpu/idt.h"
#include "header/cpu/interrupt.h"
#include "header/driver/framebuffer.h"
#include "header/driver/keyboard.h"
#include "header/filesystem/ext2.h"
#include "header/scheduler/scheduler.h"
#if KERNEL_TEST_MODE > 0
extern void kernel_test_run(void);
#endif

void kernel_setup(uint32_t multiboot_info) {
    const uint32_t *info = (const uint32_t *)(KERNEL_VIRTUAL_BASE + multiboot_info);
    uint32_t memory_kib = (info[0] & 1) ? info[2] : 7u * 1024;
    if (memory_kib > (SYSTEM_MEMORY_MB << 10) - 1024) memory_kib = (SYSTEM_MEMORY_MB << 10) - 1024;
    uint32_t memory_bytes = (memory_kib + 1024) * 1024;
    paging_initialize(memory_bytes);
    load_gdt(&_gdt_gdtr);
    gdt_install_tss();
    set_tss_kernel_current_stack();
    uint16_t tss_selector = GDT_TSS_SELECTOR;
    __asm__ volatile("ltr %0" : : "r"(tss_selector));
    pic_remap();
    initialize_idt();
    activate_keyboard_interrupt();
    framebuffer_clear();
    framebuffer_set_cursor(0, 0);
    uint32_t row = 0, col = 0;
    keyboard_state_activate();
#if KERNEL_TEST_MODE > 0
    /* Disk tests own raw sectors; the filesystem test initializes its own image. */
    kernel_test_run();
#else
    initialize_filesystem_ext2();
    if (filesystem_ext2_is_ready()) {
        scheduler_init();
        (void)user_launch_shell();
    }
#endif
    while (true) {
        struct KeyboardEvent event;
        if (!keyboard_read_event(&event) || !event.pressed || !event.has_character)
            continue;
        char c = (char)event.character;
        if (c == '\n') { ++row; col = 0; }
        else if (c == '\b') {
            if (col != 0) framebuffer_write(row, --col, ' ', 0xF, 0);
        } else {
            if (col == FRAMEBUFFER_WIDTH) { ++row; col = 0; }
            if (row < FRAMEBUFFER_HEIGHT) framebuffer_write(row, col++, c, 0xF, 0);
        }
        if (row < FRAMEBUFFER_HEIGHT)
            framebuffer_set_cursor(row, col < FRAMEBUFFER_WIDTH ? col : FRAMEBUFFER_WIDTH - 1);
    }
}

