#include "user/lib/userlib.h"

/*
 * Moves or renames a file or directory in MariFS via `SYS_MOVE`. If the
 * destination already exists as a directory, preserves the source basename
 * inside it; otherwise resolves the destination's parent directory and new name.
 */
int main(int argc, char **argv) {
    if (argc != 3) {
        u_puts_color("usage: mv <source> <destination>\n", U_COLOR_RED);
        return 1;
    }
    uint32_t cwd = (uint32_t)user_syscall(SYS_GET_CWD, 0, 0, 0);
    uint32_t src_parent = 0, dst_parent = 0;
    char src_name[256], dst_name[256];
    struct MariFSDirItem src_item, dst_item;
    if (u_fs_parent_path(cwd, argv[1], &src_parent, src_name) != 0 ||
        u_fs_lookup(src_parent, src_name, &src_item) != 0) {
        u_puts_color("error: source not found\n", U_COLOR_RED);
        return 1;
    }
    if (u_fs_resolve(cwd, argv[2], &dst_item) == 0 && dst_item.file_type == FS_FT_DIR) {
        dst_parent = dst_item.inode;
        memcpy(dst_name, src_item.name, src_item.name_len + 1u);
    } else if (u_fs_parent_path(cwd, argv[2], &dst_parent, dst_name) != 0) {
        u_puts_color("error: invalid destination\n", U_COLOR_RED);
        return 1;
    }
    struct MariFSRequest sreq = {
        .buf = NULL, .name = src_name, .name_len = (uint8_t)u_strlen(src_name),
        .parent_inode = src_parent, .buffer_size = 0, .is_directory = false
    };
    struct MariFSRequest dreq = {
        .buf = NULL, .name = dst_name, .name_len = (uint8_t)u_strlen(dst_name),
        .parent_inode = dst_parent, .buffer_size = 0, .is_directory = false
    };
    if (user_syscall(SYS_MOVE, (uintptr_t)&sreq, (uintptr_t)&dreq, 0) != 0) {
        u_puts_color("error: move failed\n", U_COLOR_RED);
        return 1;
    }
    return 0;
}
