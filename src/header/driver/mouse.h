#ifndef _MOUSE_H
#define _MOUSE_H

#include <stdint.h>
#include <stdbool.h>

struct MouseState {
    int32_t x;
    int32_t y;
    int32_t wheel;   /* monotonic scroll counter: negative=scroll up, positive=scroll down */
    uint8_t buttons; /* bit 0=left, bit 1=right, bit 2=middle */
    bool    present;
    bool    has_wheel;
};

void mouse_init(void);
void mouse_isr(void);
void mouse_get_state(struct MouseState *out);

#endif
