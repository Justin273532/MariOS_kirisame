#include "user/lib/userlib.h"

int main(int argc, char **argv) {
    uint32_t pid = 0;
    if (argc != 2 || !u_parse_u32(argv[1], &pid)) {
        u_puts_color("usage: kill <pid>\n", U_COLOR_RED);
        return 1;
    }
    if (user_syscall(SYS_KILL, pid, 0, 0) != 0) {
        u_puts_color("error: cannot kill process\n", U_COLOR_RED);
        return 1;
    }
    return 0;
}
