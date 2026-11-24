#include "user/lib/userlib.h"

#define W 240u
#define H 180u

static uint32_t fb[W * H];
static const uint32_t palette[6] = {
    0x00FFE066u, 0x006EF0FFu, 0x00FF6B7Bu, 0x005CF29Du, 0x00F285FFu, 0x00FFFFFFu
};

static void draw_brush(int32_t cx, int32_t cy, uint32_t col) {
    for (int32_t dy = -2; dy <= 2; ++dy) {
        for (int32_t dx = -2; dx <= 2; ++dx) {
            int32_t x = cx + dx, y = cy + dy;
            if (x >= 0 && y >= 20 && x < (int32_t)W && y < (int32_t)H)
                fb[(uint32_t)y * W + (uint32_t)x] = col;
        }
    }
}

static void draw_palette(uint32_t active) {
    for (uint32_t y = 0; y < 20u; ++y)
        for (uint32_t x = 0; x < W; ++x)
            fb[y * W + x] = 0x00182038u;
    for (uint32_t i = 0; i < 6u; ++i) {
        uint32_t bx = 8u + i * 36u;
        for (uint32_t y = 3u; y < 17u; ++y) {
            for (uint32_t x = bx; x < bx + 28u; ++x) {
                bool border = (i == active) && (y == 3u || y == 16u || x == bx || x == bx + 27u);
                fb[y * W + x] = border ? 0x00FFFFFFu : palette[i];
            }
        }
    }
}

int main(int argc, char **argv) {
    (void)argc; (void)argv;
    struct UserWinCreateReq req = { .x = 178, .y = 240, .width = W, .height = H, .title = "MariPaint (Mouse)" };
    int32_t win = user_syscall(SYS_WIN_CREATE, (uintptr_t)&req, 0, 0);
    if (win < 0) return 1;

    for (uint32_t i = 0; i < W * H; ++i) fb[i] = 0x000E1324u;
    uint32_t color_idx = 0;
    draw_palette(color_idx);
    (void)user_syscall(SYS_WIN_PRESENT, (uint32_t)win, (uintptr_t)fb, 0);

    for (;;) {
        struct UserWinEvent ev;
        bool dirty = false;
        while (user_syscall(SYS_WIN_POLL_EVENT, (uint32_t)win, (uintptr_t)&ev, 0) == 1) {
            if (ev.type == WIN_EVENT_CLOSE ||
                (ev.type == WIN_EVENT_KEY && ev.pressed && (ev.key == USER_KEY_ESCAPE || ev.character == 'q'))) {
                (void)user_syscall(SYS_WIN_DESTROY, (uint32_t)win, 0, 0);
                return 0;
            }
            if (ev.type == WIN_EVENT_KEY && ev.pressed && (ev.character == 'c' || ev.character == 'C')) {
                for (uint32_t i = 20u * W; i < W * H; ++i) fb[i] = 0x000E1324u;
                dirty = true;
            }
            if ((ev.type == WIN_EVENT_MOUSE_DOWN || ev.type == WIN_EVENT_MOUSE_MOVE) && (ev.buttons & 1u)) {
                if (ev.my < 20) {
                    int32_t idx = (ev.mx - 8) / 36;
                    if (idx >= 0 && idx < 6) {
                        color_idx = (uint32_t)idx;
                        draw_palette(color_idx);
                        dirty = true;
                    }
                } else {
                    draw_brush(ev.mx, ev.my, palette[color_idx]);
                    dirty = true;
                }
            }
        }
        if (dirty)
            (void)user_syscall(SYS_WIN_PRESENT, (uint32_t)win, (uintptr_t)fb, 0);
        (void)user_syscall(SYS_YIELD, 0, 0, 0);
    }
}
