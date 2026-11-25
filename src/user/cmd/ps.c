#include "user/lib/userlib.h"

static const char *state_str(uint8_t s) {
    switch (s) {
        case 1: return "READY  ";
        case 2: return "RUNNING";
        case 3: return "BLOCKED";
        case 4: return "ZOMBIE ";
        default: return "UNKNOWN";
    }
}

/*
 * Displays all active kernel processes via `SYS_PS`, printing each process's
 * PID, scheduler state (READY/RUNNING/BLOCKED/ZOMBIE), mapped user page count,
 * dynamic heap size in bytes, and executable name.
 */
int main(int argc, char **argv) {
    (void)argc; (void)argv;
    struct UserProcessInfo list[16];
    int32_t n = user_syscall(SYS_PS, (uintptr_t)list, 16u, 0);
    if (n < 0) return 1;
    u_puts_color("PID  STATE    PAGES  HEAP(B)  NAME\n", U_COLOR_YELLOW);
    for (int32_t i = 0; i < n; ++i) {
        u_put_u32(list[i].pid, U_COLOR_CYAN);
        u_puts("    ");
        u_puts_color(state_str(list[i].state), U_COLOR_GREEN);
        u_puts("  ");
        u_put_u32(list[i].page_count, U_COLOR_WHITE);
        u_puts("     ");
        u_put_u32(list[i].heap_bytes, U_COLOR_WHITE);
        u_puts("    ");
        u_puts(list[i].name);
        u_putc('\n');
    }
    return 0;
}
