#include <stdint.h>
#include <stdbool.h>
#include "header/cpu/gdt.h"
#include "header/kernel-entrypoint.h"
#include "header/cpu/idt.h"
#include "header/cpu/interrupt.h"
#include "header/cpu/portio.h"
#include "header/driver/framebuffer.h"
#include "header/driver/keyboard.h"
#if KERNEL_TEST_MODE == 0
#include "header/filesystem/ext2.h"
#include "header/kernel-ui.h"
#else
extern void kernel_test_run(void);
#endif

static void message(const char *text, uint8_t row) {
    for (uint8_t col = 0; text[col] && col < 80; ++col) {
        framebuffer_write(row, col, text[col], 0x07, 0);
        out(0xE9, text[col]);
    }
    out(0xE9, '\n');
}

#if KERNEL_TEST_MODE == 0
/* Keep the three-row header outside the editable typing area. */
static void console_newline(uint8_t *row, uint8_t *col) {
    *col = 0;
    if (++*row < 25) return;
    volatile uint16_t *video = (volatile uint16_t *)FRAMEBUFFER_MEMORY_OFFSET;
    for (uint32_t i = 3 * 80; i < 24 * 80; ++i) video[i] = video[i + 80];
    for (uint32_t i = 24 * 80; i < 25 * 80; ++i) video[i] = 0x0700;
    *row = 24;
}

static void console_delete(uint8_t row, uint8_t col) {
    volatile uint16_t *video = (volatile uint16_t *)FRAMEBUFFER_MEMORY_OFFSET;
    for (uint32_t i = col; i < 79; ++i) video[row * 80 + i] = video[row * 80 + i + 1];
    video[row * 80 + 79] = 0x0700;
}

static void console_character(uint8_t c, uint8_t *row, uint8_t *col, bool insert) {
    if (insert) {
        volatile uint16_t *video = (volatile uint16_t *)FRAMEBUFFER_MEMORY_OFFSET;
        for (uint32_t i = 79; i > *col; --i) video[*row * 80 + i] = video[*row * 80 + i - 1];
    }
    framebuffer_write(*row, *col, (char)c, 7, 0);
    if (++*col == 80) console_newline(row, col);
}

static void console_event(struct KeyboardEvent event, uint8_t *row, uint8_t *col, bool *insert) {
    if (!event.pressed || (event.modifiers & (KEY_MOD_ALT | KEY_MOD_META))) return;
    if ((event.modifiers & KEY_MOD_CTRL) && event.has_character && event.character == 12) {
        for (uint8_t r = 3; r < 25; ++r)
            for (uint8_t c = 0; c < 80; ++c) framebuffer_write(r, c, 0, 7, 0);
        *row = 3; *col = 0;
    } else if (event.has_character && !(event.modifiers & KEY_MOD_CTRL)) {
        uint8_t c = event.character;
        if (c == '\n') console_newline(row, col);
        else if (c == '\b') {
            if (*col) { --*col; console_delete(*row, *col); }
            else if (*row > 3) { --*row; *col = 79; console_delete(*row, *col); }
        } else if (c == '\t') {
            uint8_t spaces = 8 - *col % 8;
            while (spaces--) console_character(' ', row, col, *insert);
        } else if (c >= ' ' && c < 127) console_character(c, row, col, *insert);
    } else {
        switch (event.key) {
            case KEY_UP: case KEY_KP_8: if (*row > 3) --*row; break;
            case KEY_DOWN: case KEY_KP_2: if (*row < 24) ++*row; break;
            case KEY_LEFT: case KEY_KP_4: if (*col) --*col; break;
            case KEY_RIGHT: case KEY_KP_6: if (*col < 79) ++*col; break;
            case KEY_HOME: case KEY_KP_7:
                *col = 0; if (event.modifiers & KEY_MOD_CTRL) *row = 3; break;
            case KEY_END: case KEY_KP_1:
                *col = 79; if (event.modifiers & KEY_MOD_CTRL) *row = 24; break;
            case KEY_PAGE_UP: case KEY_KP_9: *row = 3; break;
            case KEY_PAGE_DOWN: case KEY_KP_3: *row = 24; break;
            case KEY_DELETE: case KEY_KP_DECIMAL: console_delete(*row, *col); break;
            case KEY_INSERT: case KEY_KP_0: if (!event.repeat) *insert = !*insert; break;
            default: break;
        }
    }
    framebuffer_set_cursor(*row, *col);
}
#endif

void kernel_setup(void) {
    load_gdt(&_gdt_gdtr);
    pic_remap();
    initialize_idt();
    framebuffer_clear();
    framebuffer_set_cursor(0, 0);
    keyboard_state_activate();
    activate_keyboard_interrupt();
    __asm__ volatile("sti" : : : "memory");
    message("MariOS - IF2130", 0);
#if KERNEL_TEST_MODE > 0
    kernel_test_run();
#else
    initialize_filesystem_ext2();
    message(filesystem_ext2_is_ready() ? "EXT2 ready" : "EXT2 unavailable: disk preserved", 1);
    kernel_ui_initialize();
    uint8_t row = 3, col = 0;
    bool insert = false;
    for (;;) {
        struct KeyboardEvent event;
        if (!keyboard_read_event(&event)) {
            __asm__ volatile("pause");
            continue;
        }
        if (kernel_ui_handle(event)) {
            if (!kernel_ui_active()) framebuffer_set_cursor(row, col);
        } else console_event(event, &row, &col, &insert);
    }
#endif
    for (;;) __asm__ volatile("hlt");
}
