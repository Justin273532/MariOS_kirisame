#ifndef _COMPOSITOR_H
#define _COMPOSITOR_H

#include <stdint.h>
#include <stdbool.h>
#include "header/user/syscall.h"

#define COMPOSITOR_MAX_WINDOWS 6u
#define COMPOSITOR_TITLEBAR_H  20u

void     compositor_init(void);
int32_t  compositor_create_window(uint32_t owner_pid, int32_t x, int32_t y,
                                  uint32_t w, uint32_t h, const char *title);
bool     compositor_get_window_dims(uint32_t caller_pid, int32_t win_id, uint32_t *out_w, uint32_t *out_h);
bool     compositor_present_window(uint32_t caller_pid, int32_t win_id, const uint32_t *rgb32);
bool     compositor_destroy_window(uint32_t caller_pid, int32_t win_id);
void     compositor_destroy_by_pid(uint32_t pid);
bool     compositor_poll_event(uint32_t caller_pid, int32_t win_id, struct UserWinEvent *out_ev);
uint32_t compositor_window_count(void);
void     compositor_composite_on_vbe(void);
void     compositor_composite_rect(int32_t rx, int32_t ry, int32_t rw, int32_t rh);
void     compositor_handle_mouse(int32_t x, int32_t y, uint8_t buttons);
bool     compositor_handle_key(uint16_t key, uint8_t ch, bool pressed, uint16_t mods);

#endif
