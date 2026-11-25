#include "header/driver/framebuffer.h"
#include "header/driver/vga.h"
#include "header/driver/vbe.h"
#include <stdbool.h>
#include "header/cpu/portio.h"

static uint32_t terminal_row, terminal_col;

static uint32_t term_height(void) {
    return vbe_is_active() ? VBE_TERM_ROWS : FRAMEBUFFER_HEIGHT;
}

void framebuffer_set_cursor(uint8_t r, uint8_t c) {
    uint32_t h = term_height();
    if (r >= h || c >= FRAMEBUFFER_WIDTH)
        return;
    terminal_row = r;
    terminal_col = c;
    if (vbe_is_active()) {
        vbe_term_set_cursor(r, c);
        return;
    }
    uint16_t position = (uint16_t)r * FRAMEBUFFER_WIDTH + c;
    if (vga_is_graphics_mode()) {
        vga_update_saved_cursor(position);
        return;
    }
    out(CURSOR_PORT_CMD, 0x0F);
    out(CURSOR_PORT_DATA, position & 0xFF);
    out(CURSOR_PORT_CMD, 0x0E);
    out(CURSOR_PORT_DATA, position >> 8);
}

void framebuffer_write(uint8_t row, uint8_t col, char c, uint8_t fg, uint8_t bg) {
    uint32_t h = term_height();
    if (row >= h || col >= FRAMEBUFFER_WIDTH)
        return;
    if (row < FRAMEBUFFER_HEIGHT) {
        volatile uint16_t *video = vga_text_buffer_ptr();
        video[(uint16_t)row * FRAMEBUFFER_WIDTH + col] =
            (uint8_t)c | (uint16_t)(fg & 15) << 8 | (uint16_t)(bg & 15) << 12;
    }
    if (vbe_is_active())
        vbe_term_draw_cell(row, col, c, fg, bg);
}

void framebuffer_clear(void) {
    terminal_row = terminal_col = 0;
    volatile uint16_t *video = vga_text_buffer_ptr();
    for (uint32_t i = 0; i < FRAMEBUFFER_WIDTH * FRAMEBUFFER_HEIGHT; ++i)
        video[i] = 0x0700;
    if (vbe_is_active()) {
        vbe_term_clear();
    } else {
        framebuffer_set_cursor(0, 0);
    }
}

/*
 * Scrolls both the legacy VGA text buffer and the VBE graphical terminal up by
 * one row whenever `terminal_row` reaches or exceeds the active screen height,
 * clearing the new bottom row and clamping the cursor row back inside bounds.
 */
static void framebuffer_scroll_if_needed(void) {
    uint32_t h = term_height();
    while (terminal_row >= h) {
        volatile uint16_t *video = vga_text_buffer_ptr();
        for (uint32_t i = 0; i < (FRAMEBUFFER_HEIGHT - 1) * FRAMEBUFFER_WIDTH; ++i)
            video[i] = video[i + FRAMEBUFFER_WIDTH];
        for (uint32_t i = (FRAMEBUFFER_HEIGHT - 1) * FRAMEBUFFER_WIDTH;
             i < FRAMEBUFFER_HEIGHT * FRAMEBUFFER_WIDTH; ++i) video[i] = 0x0700;
        if (vbe_is_active())
            vbe_term_scroll_up();
        --terminal_row;
    }
}

/*
 * Writes one character to the active console (VGA text or VBE terminal) with
 * full control-code support: handles non-destructive Left/Right cursor moves
 * (`\x02`/`\x06`), carriage return, 4-column tab expansion, newline, backspace
 * across wrapped lines, automatic line wrapping, and scrolling.
 */
void framebuffer_putc(char c, uint8_t color) {
    if (c == '\x02') {
        /* Non-destructive cursor step LEFT (used by shell Left/Right arrow editing) */
        if (terminal_col > 0) --terminal_col;
        else if (terminal_row > 0) { --terminal_row; terminal_col = FRAMEBUFFER_WIDTH - 1u; }
        framebuffer_set_cursor((uint8_t)terminal_row, (uint8_t)terminal_col);
        return;
    }
    if (c == '\x06') {
        /* Non-destructive cursor step RIGHT */
        uint32_t h = term_height();
        if (terminal_col + 1u < FRAMEBUFFER_WIDTH) ++terminal_col;
        else if (terminal_row + 1u < h) { ++terminal_row; terminal_col = 0; }
        framebuffer_set_cursor((uint8_t)terminal_row, (uint8_t)terminal_col);
        return;
    }
    if (c == '\r') {
        terminal_col = 0;
        framebuffer_set_cursor((uint8_t)terminal_row, (uint8_t)terminal_col);
        return;
    }
    if (c == '\t') {
        uint32_t spaces = 4u - (terminal_col % 4u);
        for (uint32_t i = 0; i < spaces; ++i)
            framebuffer_putc(' ', color);
        return;
    }
    bool paint = c != '\n' && c != '\b';
    if (c == '\n') { ++terminal_row; terminal_col = 0; }
    else if (c == '\b') {
        if (!terminal_col && terminal_row) { --terminal_row; terminal_col = FRAMEBUFFER_WIDTH; }
        if (terminal_col) framebuffer_write((uint8_t)terminal_row, (uint8_t)--terminal_col, ' ', color, 0);
    } else if (terminal_col == FRAMEBUFFER_WIDTH) { ++terminal_row; terminal_col = 0; }
    framebuffer_scroll_if_needed();
    if (paint) {
        framebuffer_write((uint8_t)terminal_row, (uint8_t)terminal_col++, c, color, 0);
        if (terminal_col >= FRAMEBUFFER_WIDTH) {
            terminal_col = 0;
            ++terminal_row;
            framebuffer_scroll_if_needed();
        }
    }
    framebuffer_set_cursor((uint8_t)terminal_row, (uint8_t)terminal_col);
}
