#include "user/lib/userlib.h"

int main(int argc, char **argv) {
    if (argc != 2) {
        u_puts_color("usage: mkdir <directory>\n", U_COLOR_RED);
        return 1;
    }
    uint32_t cwd = (uint32_t)user_syscall(SYS_GET_CWD, 0, 0, 0);
    uint32_t parent = 0;
    char name[256];
    if (u_fs_parent_path(cwd, argv[1], &parent, name) != 0) {
        u_puts_color("error: invalid directory path\n", U_COLOR_RED);
        return 1;
    }
    struct MariFSRequest req = {
        .buf = NULL, .name = name, .name_len = (uint8_t)u_strlen(name),
        .parent_inode = parent, .buffer_size = 0, .is_directory = true
    };
    if (user_syscall(SYS_WRITE, (uintptr_t)&req, 0, 0) != 0) {
        u_puts_color("error: mkdir failed\n", U_COLOR_RED);
        return 1;
    }
    return 0;
}
