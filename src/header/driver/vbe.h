#ifndef _VBE_H
#define _VBE_H

#include <stdint.h>
#include <stdbool.h>

#define VBE_WIDTH       640u
#define VBE_HEIGHT      480u
#define VBE_BPP         32u
#define VBE_FRAME_PIXELS (VBE_WIDTH * VBE_HEIGHT)
#define VBE_FRAME_BYTES  (VBE_FRAME_PIXELS * 4u)

/* Terminal grid inside 640x480 with 8x16 bitmap font (80x28 + 32px taskbar) */
#define VBE_TERM_COLS   80u
#define VBE_TERM_ROWS   28u
#define VBE_TASKBAR_Y   448u
#define VBE_TASKBAR_H   32u

bool      vbe_init(void);
bool      vbe_is_active(void);
uint32_t *vbe_get_backbuffer(void);
uint32_t *vbe_get_wallpaper(void);
uint32_t  vbe_ega_to_rgb32(uint8_t ega_color);

/* Low-level pixel & rectangle drawing on backbuffer + flush to LFB */
void vbe_put_pixel(int32_t x, int32_t y, uint32_t rgb);
void vbe_fill_rect(int32_t x, int32_t y, int32_t w, int32_t h, uint32_t rgb);
void vbe_blend_rect(int32_t x, int32_t y, int32_t w, int32_t h, uint32_t rgb, uint8_t alpha);
void vbe_draw_char(int32_t x, int32_t y, char c, uint32_t fg_rgb, uint32_t bg_rgb, bool transparent_bg);
void vbe_draw_char_clipped(int32_t x, int32_t y, char c, uint32_t fg_rgb,
                           int32_t cx0, int32_t cy0, int32_t cx1, int32_t cy1);
void vbe_draw_text(int32_t x, int32_t y, const char *s, uint32_t fg_rgb, uint32_t bg_rgb, bool transparent_bg);
void vbe_present(void);
void vbe_present_rect(int32_t x, int32_t y, int32_t w, int32_t h);

/* Wallpaper & Marisa Kirisame Opening Animation */
void vbe_generate_default_wallpaper(void);
bool vbe_load_wallpaper_rgb565(const uint16_t *rgb565_pixels, uint32_t pixel_count);
bool vbe_load_wallpaper_from_fs(const char *name);
void vbe_play_boot_animation(void);

/* Graphical Terminal cell rendering (over wallpaper) + Color-Preserving Scrollback */
void    vbe_term_draw_cell(uint8_t row, uint8_t col, char c, uint8_t fg, uint8_t bg);
void    vbe_term_draw_span(uint8_t row, uint8_t col, const char *text, uint8_t len, uint8_t fg, uint8_t bg);
void    vbe_term_set_cursor(uint8_t row, uint8_t col);
void    vbe_term_clear(void);
void    vbe_term_redraw_all(void);
void    vbe_term_redraw_rect(int32_t rx, int32_t ry, int32_t rw, int32_t rh);
void    vbe_term_scroll_up(void);
int32_t vbe_term_scroll_view(int32_t delta_lines);
int32_t vbe_term_get_scroll_offset(void);
void    vbe_draw_taskbar(void);

/* Exclusive Fullscreen Mode (for DOOM, Pac-Man, Native 640x480 Bad Apple) */
bool vbe_enter_fullscreen(uint32_t owner_pid, const uint8_t *palette_rgb768);
void vbe_exit_fullscreen(void);
bool vbe_set_palette(uint32_t caller_pid, const uint8_t *palette_rgb768);
bool vbe_blit_mode13h(uint32_t caller_pid, const uint8_t *pixels320x200);
bool vbe_blit_gray_rect(uint32_t caller_pid, const uint8_t *gray, uint32_t w, uint32_t h);
bool vbe_blit_rgb32(uint32_t caller_pid, const uint32_t *pixels, uint32_t w, uint32_t h);
bool vbe_is_fullscreen(void);
uint32_t vbe_fullscreen_owner(void);

/* Mouse cursor overlay hook */
void vbe_set_mouse_cursor(int32_t x, int32_t y, bool visible);
void vbe_render_mouse_overlay(void);

#endif
