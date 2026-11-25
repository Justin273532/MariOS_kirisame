#include "user/lib/userlib.h"

static void wait_ms(uint32_t ms) {
    uint32_t start = (uint32_t)user_syscall(SYS_GET_TICKS, 0, 0, 0);
    uint32_t ticks = (ms + 9u) / 10u;
    while ((uint32_t)((uint32_t)user_syscall(SYS_GET_TICKS, 0, 0, 0) - start) < ticks)
        (void)user_syscall(SYS_YIELD, 0, 0, 0);
}

/*
 * Drives the kernel PC Speaker (`SYS_SPEAKER`) from user space. Plays either a
 * built-in 8-note Marisa arpeggio (`beep melody`) or a single tone of custom
 * frequency and duration (capped at 3000 ms), pacing notes with PIT ticks.
 */
int main(int argc, char **argv) {
    if (argc >= 2 && u_streq(argv[1], "melody")) {
        /* Short Touhou Love-Colored Master Spark inspired 8-note arpeggio */
        static const uint16_t notes[] = { 523, 659, 784, 1047, 880, 784, 659, 1047 };
        static const uint16_t durs[]  = { 110, 110, 110, 160, 110, 110, 110, 240 };
        u_puts_color("Playing Marisa PC Speaker chime...\n", U_COLOR_YELLOW);
        for (uint32_t i = 0; i < 8u; ++i) {
            (void)user_syscall(SYS_SPEAKER, notes[i], durs[i], 0);
            wait_ms(durs[i] + 20u);
        }
        (void)user_syscall(SYS_SPEAKER, 0, 0, 0);
        return 0;
    }
    uint32_t freq = 880u, ms = 180u;
    if (argc >= 2) (void)u_parse_u32(argv[1], &freq);
    if (argc >= 3) (void)u_parse_u32(argv[2], &ms);
    if (ms > 3000u) ms = 3000u;
    u_puts("PC Speaker beep: "); u_put_u32(freq, U_COLOR_CYAN);
    u_puts(" Hz for "); u_put_u32(ms, U_COLOR_YELLOW); u_puts(" ms\n");
    (void)user_syscall(SYS_SPEAKER, freq, ms, 0);
    wait_ms(ms + 20u);
    (void)user_syscall(SYS_SPEAKER, 0, 0, 0);
    return 0;
}
