#ifndef _VGA_H
#define _VGA_H

#include <stdint.h>
#include <stdbool.h>

#define VGA_GFX_WIDTH         320u
#define VGA_GFX_HEIGHT        200u
#define VGA_GFX_FRAME_SIZE    (VGA_GFX_WIDTH * VGA_GFX_HEIGHT)
#define VGA_GFX_MEMORY_OFFSET 0xC00A0000u
#define VGA_PALETTE_SIZE      768u

bool vga_is_graphics_mode(void);
uint32_t vga_get_owner_pid(void);
volatile uint16_t *vga_text_buffer_ptr(void);
void vga_update_saved_cursor(uint16_t position);
bool vga_enter_mode13h(uint32_t owner_pid, const uint8_t *palette_rgb768);
void vga_exit_mode13h(void);
bool vga_set_palette_mode13h(uint32_t caller_pid, const uint8_t *palette_rgb768);
bool vga_blit_mode13h(uint32_t caller_pid, const uint8_t *pixels);

#endif
