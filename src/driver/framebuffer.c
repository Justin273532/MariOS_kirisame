#include "header/driver/framebuffer.h"
#include "header/cpu/portio.h"

void framebuffer_set_cursor(uint8_t r, uint8_t c) {
    if (r >= 25 || c >= 80)
        return;
    uint16_t position = (uint16_t)r * 80 + c;
    out(CURSOR_PORT_CMD, 0x0F);
    out(CURSOR_PORT_DATA, position & 0xFF);
    out(CURSOR_PORT_CMD, 0x0E);
    out(CURSOR_PORT_DATA, position >> 8);
}

void framebuffer_write(uint8_t row, uint8_t col, char c, uint8_t fg, uint8_t bg) {
    if (row >= 25 || col >= 80)
        return;
    volatile uint16_t *video = (volatile uint16_t *)FRAMEBUFFER_MEMORY_OFFSET;
    video[(uint16_t)row * 80 + col] =
        (uint8_t)c | (uint16_t)(fg & 15) << 8 | (uint16_t)(bg & 15) << 12;
}

void framebuffer_clear(void) {
    volatile uint16_t *video = (volatile uint16_t *)FRAMEBUFFER_MEMORY_OFFSET;
    for (uint32_t i = 0; i < 80 * 25; ++i)
        video[i] = 0x0700;
    framebuffer_set_cursor(0, 0);
}
