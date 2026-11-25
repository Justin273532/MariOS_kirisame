#include "user/lib/userlib.h"

static void format_two(char *dst, uint8_t value) {
    dst[0] = (char)('0' + (value / 10u) % 10u);
    dst[1] = (char)('0' + (value % 10u));
}

/*
 * Live CMOS clock daemon (`clock` / `clock --bg`). Polls `SYS_GET_TIME` in a
 * cooperative yield loop and paints `HH:MM:SS` onto the bottom-right terminal
 * overlay (row `0xFF`, col 72) via `SYS_PUTS_AT`; foreground runs listen for
 * Q/Esc to erase the overlay and exit cleanly.
 */
int main(int argc, char **argv) {
    bool background_mode = false;
    for (int i = 1; i < argc; ++i) {
        if (u_streq(argv[i], "--bg")) background_mode = true;
    }

    if (!background_mode) {
        u_puts_color("Clock running at bottom-right (press Q, Esc, or Ctrl+C to stop; or use 'clock &' / 'exec clock')\n",
                     U_COLOR_YELLOW);
    }

    struct CMOSTime now;
    char display[8] = "00:00:00";
    uint8_t last_second = 0xFF;
    uint32_t refresh_counter = 0;

    for (;;) {
        if (!background_mode) {
            struct UserKeyEvent ev;
            while (user_syscall(SYS_READ_KEY, (uintptr_t)&ev, 0, 0) == 1) {
                if (ev.pressed && (ev.key == USER_KEY_ESCAPE || ev.character == 'q' || ev.character == 'Q')) {
                    uint32_t clr_geom = (0xFFu << 16) | (72u << 8) | 8u;
                    (void)user_syscall(SYS_PUTS_AT, (uintptr_t)"        ", clr_geom, 0x0Fu);
                    u_puts_color("Clock stopped.\n", U_COLOR_CYAN);
                    return 0;
                }
            }
        }
        if (user_syscall(SYS_GET_TIME, (uintptr_t)&now, 0, 0) == 0) {
            if (now.second != last_second || (refresh_counter++ & 31u) == 0) {
                last_second = now.second;
                format_two(display + 0, now.hour);
                display[2] = ':';
                format_two(display + 3, now.minute);
                display[5] = ':';
                format_two(display + 6, now.second);
                /* Bottom-right of terminal area: row 0xFF (bottom-most), col 72, length 8 */
                uint32_t geom = (0xFFu << 16) | (72u << 8) | 8u;
                (void)user_syscall(SYS_PUTS_AT, (uintptr_t)display, geom, 0x0Fu);
            }
        }
        (void)user_syscall(SYS_YIELD, 0, 0, 0);
    }
    return 0;
}
