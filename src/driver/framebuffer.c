#include "header/driver/framebuffer.h"
#include <stdbool.h>
#include "header/cpu/portio.h"

static uint32_t terminal_row, terminal_col;

void framebuffer_set_cursor(uint8_t r, uint8_t c) {
    if (r >= FRAMEBUFFER_HEIGHT || c >= FRAMEBUFFER_WIDTH)
        return;
    uint16_t position = (uint16_t)r * FRAMEBUFFER_WIDTH + c;
    out(CURSOR_PORT_CMD, 0x0F);
    out(CURSOR_PORT_DATA, position & 0xFF);
    out(CURSOR_PORT_CMD, 0x0E);
    out(CURSOR_PORT_DATA, position >> 8);
}

void framebuffer_write(uint8_t row, uint8_t col, char c, uint8_t fg, uint8_t bg) {
    if (row >= FRAMEBUFFER_HEIGHT || col >= FRAMEBUFFER_WIDTH)
        return;
    volatile uint16_t *video = (volatile uint16_t *)FRAMEBUFFER_MEMORY_OFFSET;
    video[(uint16_t)row * FRAMEBUFFER_WIDTH + col] =
        (uint8_t)c | (uint16_t)(fg & 15) << 8 | (uint16_t)(bg & 15) << 12;
}

void framebuffer_clear(void) {
    terminal_row = terminal_col = 0;
    volatile uint16_t *video = (volatile uint16_t *)FRAMEBUFFER_MEMORY_OFFSET;
    for (uint32_t i = 0; i < FRAMEBUFFER_WIDTH * FRAMEBUFFER_HEIGHT; ++i)
        video[i] = 0x0700;
    framebuffer_set_cursor(0, 0);
}

/* Chapter 3 terminal output; scrolling keeps a long REPL usable. */
void framebuffer_putc(char c, uint8_t color) {
    bool paint = c != '\n' && c != '\b';
    if (c == '\n') { ++terminal_row; terminal_col = 0; }
    else if (c == '\b') {
        if (!terminal_col && terminal_row) { --terminal_row; terminal_col = FRAMEBUFFER_WIDTH; }
        if (terminal_col) framebuffer_write(terminal_row, --terminal_col, ' ', color, 0);
    } else if (terminal_col == FRAMEBUFFER_WIDTH) { ++terminal_row; terminal_col = 0; }
    while (terminal_row >= FRAMEBUFFER_HEIGHT) {
        volatile uint16_t *video = (volatile uint16_t *)FRAMEBUFFER_MEMORY_OFFSET;
        for (uint32_t i = 0; i < (FRAMEBUFFER_HEIGHT - 1) * FRAMEBUFFER_WIDTH; ++i)
            video[i] = video[i + FRAMEBUFFER_WIDTH];
        for (uint32_t i = (FRAMEBUFFER_HEIGHT - 1) * FRAMEBUFFER_WIDTH;
             i < FRAMEBUFFER_HEIGHT * FRAMEBUFFER_WIDTH; ++i) video[i] = 0x0700;
        --terminal_row;
    }
    if (paint) framebuffer_write(terminal_row, terminal_col++, c, color, 0);
    framebuffer_set_cursor(terminal_row, terminal_col < FRAMEBUFFER_WIDTH ? terminal_col : FRAMEBUFFER_WIDTH - 1);
}
