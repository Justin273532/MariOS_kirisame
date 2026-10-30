#include <stdbool.h>
#include "header/cpu/gdt.h"
#include "header/kernel-entrypoint.h"
#include "header/cpu/idt.h"
#include "header/cpu/interrupt.h"
#include "header/driver/framebuffer.h"
#include "header/driver/keyboard.h"
#if KERNEL_TEST_MODE == 0
#include "header/filesystem/ext2.h"
#else
extern void kernel_test_run(void);
#endif

void kernel_setup(void) {
    load_gdt(&_gdt_gdtr);
    pic_remap();
    initialize_idt();
    activate_keyboard_interrupt();
    framebuffer_clear();
    framebuffer_set_cursor(0, 0);
    keyboard_state_activate();
#if KERNEL_TEST_MODE > 0
    kernel_test_run();
#else
    initialize_filesystem_ext2();
#endif
    /* Book 1.3.3 (p. 60): character echo. Enter/Backspace handling
     * stays here, outside the keyboard ISR and framebuffer driver. */
    uint32_t cursor = 0;
    uint32_t line_start = 0;
    while (true) {
        char c;
        get_keyboard_buffer(&c);
        if (c) {
            if (c == '\n') {
                if (cursor < 80 * 25)
                    cursor = ((cursor / 80) + 1) * 80;
                line_start = cursor;
            } else if (c == '\b') {
                if (cursor > line_start) {
                    --cursor;
                    framebuffer_write(cursor / 80, cursor % 80, ' ', 0xF, 0);
                }
            } else if (cursor < 80 * 25) {
                framebuffer_write(cursor / 80, cursor % 80, c, 0xF, 0);
                ++cursor;
            }
            framebuffer_set_cursor(cursor / 80, cursor % 80);
        }
    }
}
