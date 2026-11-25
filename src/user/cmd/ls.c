#include "user/lib/userlib.h"

/*
 * Lists directory contents in MariFS for the current working directory or an
 * optional target path. Supports `-l` for long output showing type (`DIR`/`FILE`)
 * and byte size, color-coding directories in blue with a trailing `/`.
 */
int main(int argc, char **argv) {
    uint32_t cwd = (uint32_t)user_syscall(SYS_GET_CWD, 0, 0, 0);
    uint32_t dir_id = cwd;
    bool long_fmt = false;
    const char *target = NULL;
    for (int i = 1; i < argc; ++i) {
        if (u_streq(argv[i], "-l")) long_fmt = true;
        else target = argv[i];
    }
    if (target) {
        struct MariFSDirItem info;
        if (u_fs_resolve(cwd, target, &info) != 0 || info.file_type != FS_FT_DIR) {
            u_puts_color("error: directory not found\n", U_COLOR_RED);
            return 1;
        }
        dir_id = info.inode;
    }
    struct MariFSDirItem item;
    for (uint32_t idx = 0; u_fs_list(dir_id, idx, &item) == 0; ++idx) {
        if (long_fmt) {
            u_puts_color(item.file_type == FS_FT_DIR ? "DIR  " : "FILE ",
                         item.file_type == FS_FT_DIR ? U_COLOR_BLUE : U_COLOR_GREEN);
            u_put_u32(item.size, U_COLOR_YELLOW);
            u_puts("\t");
        }
        u_puts_color(item.name, item.file_type == FS_FT_DIR ? U_COLOR_BLUE : U_COLOR_WHITE);
        if (item.file_type == FS_FT_DIR) u_putc_color('/', U_COLOR_BLUE);
        u_putc('\n');
    }
    return 0;
}
