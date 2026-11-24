#include "user/lib/userlib.h"

int main(int argc, char **argv) {
    (void)argc; (void)argv;
    u_puts_color("Rebooting MariOS_kirisame...\n", U_COLOR_YELLOW);
    (void)user_syscall(SYS_POWER, 1, 0, 0);
    return 0;
}
