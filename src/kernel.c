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
    activate_keyboard_interrupt();
    initialize_idt();
    framebuffer_clear();
    framebuffer_set_cursor(0, 0);
    keyboard_state_activate();
#if KERNEL_TEST_MODE > 0
    kernel_test_run();
#else
    initialize_filesystem_ext2();
#endif
    /* Book 1.3.3 (p. 60): consume keyboard characters and echo to VGA.
     * Handle line endings and screen bounds here, outside the drivers.
     */
    int row = 0, col = 0;
    int line_start = 0;
    while (true) {
        char c;
        get_keyboard_buffer(&c);
        if (!c)
            continue;

        if (c == '\n') {
            ++row;
            col = 0;
            line_start = row * 80;
        } else if (c == '\b') {
            if (row * 80 + col > line_start) {
                if (col == 0) {
                    --row;
                    col = 80;
                }
                --col;
                framebuffer_write(row, col, ' ', 0xF, 0);
            }
        } else if (c >= ' ' && c <= '~') {
            framebuffer_write(row, col, c, 0xF, 0);
            if (++col >= 80) {
                ++row;
                col = 0;
            }
        } else {
            continue;
        }

        if (row >= 25) {
            /* Text scrolling uses the framebuffer, as described in Book 1.1. */
            volatile uint16_t *video = (volatile uint16_t *)FRAMEBUFFER_MEMORY_OFFSET;
            for (int i = 0; i < 24 * 80; ++i)
                video[i] = video[i + 80];
            for (int i = 0; i < 80; ++i)
                framebuffer_write(24, i, ' ', 0xF, 0);
            row = 24;
            line_start = line_start >= 80 ? line_start - 80 : 0;
        }
        framebuffer_set_cursor(row, col);
    }
}
