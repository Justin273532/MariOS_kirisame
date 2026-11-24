#include "user/lib/userlib.h"

int main(int argc, char **argv) {
    (void)argc; (void)argv;
    u_puts_color("Shutting down MariOS_kirisame... Oyasumi da ze!\n", U_COLOR_YELLOW);
    (void)user_syscall(SYS_POWER, 0, 0, 0);
    return 0;
}
