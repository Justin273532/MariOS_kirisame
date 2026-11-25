#include "user/lib/userlib.h"

#define W 240u
#define H 180u
#define PAL_H 24u

static uint32_t fb[W * H];
static const uint32_t palette[6] = {
    0x00FFE066u, /* 1: Marisa Gold */
    0x006EF0FFu, /* 2: Cyan */
    0x00FF6B7Bu, /* 3: Coral Red */
    0x005CF29Du, /* 4: Mint Green */
    0x00F285FFu, /* 5: Magenta */
    0x00FFFFFFu, /* 6: White */
};

static void draw_brush(int32_t cx, int32_t cy, uint32_t col) {
    for (int32_t dy = -2; dy <= 2; ++dy) {
        for (int32_t dx = -2; dx <= 2; ++dx) {
            int32_t x = cx + dx, y = cy + dy;
            if (x >= 0 && y >= (int32_t)PAL_H && x < (int32_t)W && y < (int32_t)H)
                fb[(uint32_t)y * W + (uint32_t)x] = col;
        }
    }
}

/*
 * Connects two mouse sample points `(x0, y0)` and `(x1, y1)` using Bresenham's
 * integer line algorithm, stamping a 5x5 brush at every pixel step so fast mouse
 * drags produce smooth continuous strokes without dotted gaps.
 */
static void draw_stroke(int32_t x0, int32_t y0, int32_t x1, int32_t y1, uint32_t col) {
    int32_t dx = x1 > x0 ? x1 - x0 : x0 - x1;
    int32_t sx = x0 < x1 ? 1 : -1;
    int32_t dy = -(y1 > y0 ? y1 - y0 : y0 - y1);
    int32_t sy = y0 < y1 ? 1 : -1;
    int32_t err = dx + dy;
    for (;;) {
        draw_brush(x0, y0, col);
        if (x0 == x1 && y0 == y1) break;
        int32_t e2 = 2 * err;
        if (e2 >= dy) { err += dy; x0 += sx; }
        if (e2 <= dx) { err += dx; y0 += sy; }
    }
}

static void draw_palette(uint32_t active) {
    for (uint32_t y = 0; y < PAL_H; ++y)
        for (uint32_t x = 0; x < W; ++x)
            fb[y * W + x] = (y == PAL_H - 1u) ? 0x003B4A6Eu : 0x00182038u;

    for (uint32_t i = 0; i < 6u; ++i) {
        uint32_t bx = 8u + i * 38u;
        uint32_t bw = 32u;
        for (uint32_t y = 3u; y < 20u; ++y) {
            for (uint32_t x = bx; x < bx + bw; ++x) {
                bool outer = (y == 3u || y == 19u || x == bx || x == bx + bw - 1u);
                bool inner = (y == 4u || y == 18u || x == bx + 1u || x == bx + bw - 2u);
                if (i == active && outer)
                    fb[y * W + x] = 0x00FFFFFFu;
                else if (i == active && inner)
                    fb[y * W + x] = 0x000E1324u;
                else
                    fb[y * W + x] = palette[i];
            }
        }
    }
}

static void clear_canvas(void) {
    for (uint32_t i = PAL_H * W; i < W * H; ++i)
        fb[i] = 0x000E1324u;
}

int main(int argc, char **argv) {
    (void)argc; (void)argv;
    struct UserWinCreateReq req = { .x = 178, .y = 240, .width = W, .height = H, .title = "MariPaint (1-6/C)" };
    int32_t win = user_syscall(SYS_WIN_CREATE, (uintptr_t)&req, 0, 0);
    if (win < 0) return 1;

    uint32_t color_idx = 0;
    clear_canvas();
    draw_palette(color_idx);
    (void)user_syscall(SYS_WIN_PRESENT, (uint32_t)win, (uintptr_t)fb, 0);

    bool drawing = false;
    int32_t last_x = 0, last_y = 0;

    for (;;) {
        struct UserWinEvent ev;
        bool dirty = false;
        while (user_syscall(SYS_WIN_POLL_EVENT, (uint32_t)win, (uintptr_t)&ev, 0) == 1) {
            if (ev.type == WIN_EVENT_CLOSE ||
                (ev.type == WIN_EVENT_KEY && ev.pressed && (ev.key == USER_KEY_ESCAPE || ev.character == 'q' || ev.character == 'Q'))) {
                (void)user_syscall(SYS_WIN_DESTROY, (uint32_t)win, 0, 0);
                return 0;
            }
            if (ev.type == WIN_EVENT_KEY && ev.pressed) {
                if (ev.character == 'c' || ev.character == 'C') {
                    clear_canvas();
                    dirty = true;
                } else if (ev.character >= '1' && ev.character <= '6') {
                    color_idx = (uint32_t)(ev.character - '1');
                    draw_palette(color_idx);
                    dirty = true;
                }
            }
            if (ev.type == WIN_EVENT_MOUSE_UP) {
                drawing = false;
            } else if ((ev.type == WIN_EVENT_MOUSE_DOWN || ev.type == WIN_EVENT_MOUSE_MOVE) && (ev.buttons & 1u)) {
                if (ev.my < (int32_t)PAL_H) {
                    drawing = false;
                    if (ev.mx >= 8) {
                        uint32_t off = (uint32_t)(ev.mx - 8);
                        uint32_t idx = off / 38u;
                        uint32_t rem = off % 38u;
                        if (idx < 6u && rem < 32u) {
                            color_idx = idx;
                            draw_palette(color_idx);
                            dirty = true;
                        }
                    }
                } else {
                    if (drawing && ev.type == WIN_EVENT_MOUSE_MOVE)
                        draw_stroke(last_x, last_y, ev.mx, ev.my, palette[color_idx]);
                    else
                        draw_brush(ev.mx, ev.my, palette[color_idx]);
                    last_x = ev.mx;
                    last_y = ev.my;
                    drawing = true;
                    dirty = true;
                }
            } else if (ev.type == WIN_EVENT_MOUSE_MOVE && !(ev.buttons & 1u)) {
                drawing = false;
            }
        }
        if (dirty)
            (void)user_syscall(SYS_WIN_PRESENT, (uint32_t)win, (uintptr_t)fb, 0);
        (void)user_syscall(SYS_YIELD, 0, 0, 0);
    }
}
