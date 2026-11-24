#ifndef _KEYBOARD_H
#define _KEYBOARD_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include "header/cpu/interrupt.h"

/* Scancode set 1 (E0-prefixed keys use bit 8 in KeyboardKey). */
#define EXT_SCANCODE_UP        0x48
#define EXT_SCANCODE_DOWN      0x50
#define EXT_SCANCODE_LEFT      0x4B
#define EXT_SCANCODE_RIGHT     0x4D

#define KEYBOARD_DATA_PORT          0x60
#define KEYBOARD_STATUS_PORT        0x64
#define KEYBOARD_STATUS_OUTPUT_FULL 0x01u
#define KEYBOARD_STATUS_INPUT_FULL  0x02u
#define EXTENDED_SCANCODE_BYTE      0xE0
#define KEYBOARD_EVENT_CAPACITY     128u

enum KeyboardKey {
    KEY_ESCAPE = 0x01, KEY_BACKSPACE = 0x0E, KEY_TAB = 0x0F,
    KEY_ENTER = 0x1C, KEY_LEFT_CTRL = 0x1D, KEY_LEFT_SHIFT = 0x2A,
    KEY_RIGHT_SHIFT = 0x36, KEY_KP_MULTIPLY = 0x37, KEY_LEFT_ALT = 0x38,
    KEY_SPACE = 0x39, KEY_CAPS_LOCK = 0x3A,
    KEY_F1 = 0x3B, KEY_F2, KEY_F3, KEY_F4, KEY_F5, KEY_F6,
    KEY_F7, KEY_F8, KEY_F9, KEY_F10,
    KEY_NUM_LOCK = 0x45, KEY_SCROLL_LOCK = 0x46,
    KEY_KP_7 = 0x47, KEY_KP_8, KEY_KP_9, KEY_KP_MINUS,
    KEY_KP_4, KEY_KP_5, KEY_KP_6, KEY_KP_PLUS,
    KEY_KP_1, KEY_KP_2, KEY_KP_3, KEY_KP_0, KEY_KP_DECIMAL,
    KEY_SYSRQ = 0x54, KEY_F11 = 0x57, KEY_F12 = 0x58,
    KEY_KP_ENTER = 0x11C, KEY_RIGHT_CTRL = 0x11D,
    KEY_KP_DIVIDE = 0x135, KEY_PRINT_SCREEN = 0x137,
    KEY_RIGHT_ALT = 0x138, KEY_BREAK = 0x146,
    KEY_HOME = 0x147, KEY_UP, KEY_PAGE_UP,
    KEY_LEFT = 0x14B, KEY_RIGHT = 0x14D,
    KEY_END = 0x14F, KEY_DOWN, KEY_PAGE_DOWN, KEY_INSERT, KEY_DELETE,
    KEY_LEFT_META = 0x15B, KEY_RIGHT_META, KEY_MENU,
    KEY_PAUSE = 0x200
};

enum KeyboardModifier {
    KEY_MOD_LSHIFT = 1u << 0, KEY_MOD_RSHIFT = 1u << 1,
    KEY_MOD_LCTRL = 1u << 2, KEY_MOD_RCTRL = 1u << 3,
    KEY_MOD_LALT = 1u << 4, KEY_MOD_RALT = 1u << 5,
    KEY_MOD_LMETA = 1u << 6, KEY_MOD_RMETA = 1u << 7,
    KEY_MOD_CAPS = 1u << 8, KEY_MOD_NUM = 1u << 9,
    KEY_MOD_SCROLL = 1u << 10,
    KEY_MOD_SHIFT = KEY_MOD_LSHIFT | KEY_MOD_RSHIFT,
    KEY_MOD_CTRL = KEY_MOD_LCTRL | KEY_MOD_RCTRL,
    KEY_MOD_ALT = KEY_MOD_LALT | KEY_MOD_RALT,
    KEY_MOD_META = KEY_MOD_LMETA | KEY_MOD_RMETA
};

struct KeyboardEvent {
    uint16_t key;
    uint16_t modifiers; /* Snapshot after this press/release. */
    uint8_t character;  /* US ASCII when has_character is true. */
    bool has_character;
    bool pressed;
    bool repeat;
};

extern const char keyboard_scancode_1_to_ascii_map[256];

/* Retained for compatibility with the original kit header. */
struct KeyboardDriverState {
    bool read_extended_mode;
    bool keyboard_input_on;
    char keyboard_buffer;
} __attribute((packed));

void keyboard_state_activate(void);
void keyboard_state_deactivate(void);

/* Reads and clears the latest non-NUL character received by the keyboard. */
void get_keyboard_buffer(char *buf);

/* Nonblocking event FIFO, independent of the legacy character buffer. */
bool keyboard_read_event(struct KeyboardEvent *event);
uint16_t keyboard_get_modifiers(void);
/* Live real-time held-key bitmask for smooth 3D/arcade games without typematic stutter. */
uint32_t keyboard_get_held_mask(void);
/* Cumulative counter; overflow drops newest events but updates key state. */
uint32_t keyboard_get_dropped_events(void);

/* Caller must have interrupts disabled; intended for IRQ1 and decoder tests. */
void keyboard_handle_scancode(uint8_t scancode);
void keyboard_isr(void);
bool keyboard_consume_ctrl_c(void);

#endif
