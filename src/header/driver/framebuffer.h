#ifndef _FRAMEBUFFER_H
#define _FRAMEBUFFER_H

#include <stdint.h>

#define FRAMEBUFFER_MEMORY_OFFSET ((uint8_t *)0xB8000)
#define CURSOR_PORT_CMD 0x03D4
#define CURSOR_PORT_DATA 0x03D5

/* Write one ASCII cell at row 0..24, column 0..79. Colors use four bits. */
void framebuffer_write(uint8_t row, uint8_t col, char c, uint8_t fg, uint8_t bg);
/* Position the hardware cursor using the same zero-based coordinates. */
void framebuffer_set_cursor(uint8_t r, uint8_t c);
/* Clear all 80x25 cells to character 0 and gray-on-black color 0x07. */
void framebuffer_clear(void);

#endif
