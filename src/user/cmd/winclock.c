#include "user/lib/userlib.h"

#define W 180u
#define H 160u

static uint32_t fb[W * H];

static void put_px(int32_t x, int32_t y, uint32_t c) {
    if (x >= 0 && y >= 0 && x < (int32_t)W && y < (int32_t)H)
        fb[(uint32_t)y * W + (uint32_t)x] = c;
}

/*
 * Rasterizes a 1-pixel line from `(x0, y0)` to `(x1, y1)` onto the clock window's
 * RGB32 canvas using Bresenham's integer line algorithm (used to draw the analog
 * hour, minute, and second hands plus dial tick marks without floating point).
 */
static void draw_line(int32_t x0, int32_t y0, int32_t x1, int32_t y1, uint32_t c) {
    int32_t dx = x1 > x0 ? x1 - x0 : x0 - x1;
    int32_t sx = x0 < x1 ? 1 : -1;
    int32_t dy = -(y1 > y0 ? y1 - y0 : y0 - y1);
    int32_t sy = y0 < y1 ? 1 : -1;
    int32_t err = dx + dy;
    for (;;) {
        put_px(x0, y0, c);
        if (x0 == x1 && y0 == y1) break;
        int32_t e2 = 2 * err;
        if (e2 >= dy) { err += dy; x0 += sx; }
        if (e2 <= dx) { err += dx; y0 += sy; }
    }
}

/* 60-step fixed-point sin/cos * 100 */
static const int8_t sin60[60] = {
    0,10,21,31,41,50,59,67,74,81,87,91,95,98,99,100,
    99,98,95,91,87,81,74,67,59,50,41,31,21,10,0,-10,
    -21,-31,-41,-50,-59,-67,-74,-81,-87,-91,-95,-98,-99,-100,
    -99,-98,-95,-91,-87,-81,-74,-67,-59,-50,-41,-31,-21,-10
};

/* 3x5 tiny digits for digital clock footer */
static const uint16_t dig3x5[11] = {
    0x7B6F, 0x2492, 0x73E7, 0x73CF, 0x5BC9, 0x79CF, 0x79EF, 0x7249, 0x7BEF, 0x7BCF, 0x0410
};

static void draw_digit(int32_t ox, int32_t oy, int d, uint32_t col) {
    uint16_t m = dig3x5[d];
    for (int r = 0; r < 5; ++r) {
        for (int c = 0; c < 3; ++c) {
            if (m & (1u << (14 - (r * 3 + c)))) {
                put_px(ox + c * 2, oy + r * 2, col);
                put_px(ox + c * 2 + 1, oy + r * 2, col);
                put_px(ox + c * 2, oy + r * 2 + 1, col);
                put_px(ox + c * 2 + 1, oy + r * 2 + 1, col);
            }
        }
    }
}

int main(int argc, char **argv) {
    (void)argc; (void)argv;
    struct UserWinCreateReq req = { .x = 446, .y = 14, .width = W, .height = H, .title = "Marisa Clock" };
    int32_t win = user_syscall(SYS_WIN_CREATE, (uintptr_t)&req, 0, 0);
    if (win < 0) {
        u_puts_color("error: compositor window failed\n", U_COLOR_RED);
        return 1;
    }

    uint8_t last_sec = 0xFFu;
    for (;;) {
        struct UserWinEvent ev;
        while (user_syscall(SYS_WIN_POLL_EVENT, (uint32_t)win, (uintptr_t)&ev, 0) == 1) {
            if (ev.type == WIN_EVENT_CLOSE ||
                (ev.type == WIN_EVENT_KEY && ev.pressed &&
                 (ev.key == USER_KEY_ESCAPE || ev.character == 'q' || ev.character == 'Q'))) {
                (void)user_syscall(SYS_WIN_DESTROY, (uint32_t)win, 0, 0);
                return 0;
            }
        }

        struct CMOSTime now;
        if (user_syscall(SYS_GET_TIME, (uintptr_t)&now, 0, 0) == 0 && now.second != last_sec) {
            now.hour %= 24u;
            now.minute %= 60u;
            now.second %= 60u;
            last_sec = now.second;
            for (uint32_t y = 0; y < H; ++y) {
                uint32_t bg = 0x0010162Cu + ((y / 8u) << 8);
                for (uint32_t x = 0; x < W; ++x) fb[y * W + x] = bg;
            }
            int32_t cx = 90, cy = 68, rad = 52;
            /* Clock rim + hour ticks */
            for (int a = 0; a < 60; ++a) {
                int32_t sx = sin60[a];
                int32_t cy_v = -sin60[(a + 15) % 60];
                int32_t px = cx + (sx * rad) / 100;
                int32_t py = cy + (cy_v * rad) / 100;
                put_px(px, py, 0x00FFE066u);
                if (a % 5 == 0) {
                    int32_t ix = cx + (sx * (rad - 6)) / 100;
                    int32_t iy = cy + (cy_v * (rad - 6)) / 100;
                    draw_line(ix, iy, px, py, 0x00FFE066u);
                }
            }
            /* Hour, Minute, Second hands */
            int h_ang = ((now.hour % 12u) * 5u + now.minute / 12u) % 60u;
            int m_ang = now.minute % 60u;
            int s_ang = now.second % 60u;
            draw_line(cx, cy, cx + (sin60[h_ang] * 28) / 100, cy - (sin60[(h_ang + 15) % 60] * 28) / 100, 0x00FFFFFFu);
            draw_line(cx, cy, cx + (sin60[m_ang] * 40) / 100, cy - (sin60[(m_ang + 15) % 60] * 40) / 100, 0x006EF0FFu);
            draw_line(cx, cy, cx + (sin60[s_ang] * 46) / 100, cy - (sin60[(s_ang + 15) % 60] * 46) / 100, 0x00FF6B7Bu);
            put_px(cx, cy, 0x00FFE066u);

            /* Digital HH:MM:SS bar */
            int32_t ox = 46, oy = 136;
            draw_digit(ox + 0,  oy, now.hour / 10, 0x00FFE066u);
            draw_digit(ox + 10, oy, now.hour % 10, 0x00FFE066u);
            draw_digit(ox + 20, oy, 10, 0x006EF0FFu);
            draw_digit(ox + 30, oy, now.minute / 10, 0x00FFE066u);
            draw_digit(ox + 40, oy, now.minute % 10, 0x00FFE066u);
            draw_digit(ox + 50, oy, 10, 0x006EF0FFu);
            draw_digit(ox + 60, oy, now.second / 10, 0x005CF29Du);
            draw_digit(ox + 70, oy, now.second % 10, 0x005CF29Du);

            (void)user_syscall(SYS_WIN_PRESENT, (uint32_t)win, (uintptr_t)fb, 0);
        }
        (void)user_syscall(SYS_YIELD, 0, 0, 0);
    }
}
