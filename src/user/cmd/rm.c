#include "user/lib/userlib.h"

/*
 * Recursively deletes a file or non-empty directory subtree (`rm -r`). For
 * directories, repeatedly pops child index 0 until the folder is empty (since
 * each delete shifts remaining indices), then removes the directory itself.
 */
static int remove_recursive(uint32_t parent_id, const char *name, bool is_dir, uint32_t depth) {
    if (depth > 32u) return -1;
    if (is_dir) {
        struct MariFSDirItem dir;
        if (u_fs_lookup(parent_id, name, &dir) != 0) return -1;
        for (;;) {
            struct MariFSDirItem child;
            if (u_fs_list(dir.inode, 0, &child) != 0) break;
            if (remove_recursive(dir.inode, child.name, child.file_type == FS_FT_DIR, depth + 1u) != 0)
                return -1;
        }
    }
    struct MariFSRequest req = {
        .buf = NULL, .name = (char *)name, .name_len = (uint8_t)u_strlen(name),
        .parent_inode = parent_id, .buffer_size = 0, .is_directory = is_dir
    };
    return user_syscall(SYS_DELETE, (uintptr_t)&req, 0, 0);
}

int main(int argc, char **argv) {
    bool recursive = false;
    int argi = 1;
    if (argi < argc && (u_streq(argv[argi], "-r") || u_streq(argv[argi], "-rf"))) {
        recursive = true;
        ++argi;
    }
    if (argc - argi != 1) {
        u_puts_color("usage: rm [-r] <target>\n", U_COLOR_RED);
        return 1;
    }
    uint32_t cwd = (uint32_t)user_syscall(SYS_GET_CWD, 0, 0, 0);
    uint32_t parent = 0;
    char name[256];
    struct MariFSDirItem target;
    if (u_fs_parent_path(cwd, argv[argi], &parent, name) != 0 ||
        u_fs_lookup(parent, name, &target) != 0) {
        u_puts_color("error: target not found\n", U_COLOR_RED);
        return 1;
    }
    if (target.file_type == FS_FT_DIR) {
        if (recursive) {
            if (remove_recursive(parent, name, true, 0) != 0) {
                u_puts_color("error: recursive remove failed\n", U_COLOR_RED);
                return 1;
            }
            return 0;
        }
        struct MariFSRequest req = {
            .buf = NULL, .name = name, .name_len = (uint8_t)u_strlen(name),
            .parent_inode = parent, .buffer_size = 0, .is_directory = true
        };
        if (user_syscall(SYS_DELETE, (uintptr_t)&req, 0, 0) != 0) {
            u_puts_color("error: directory not empty (use rm -r)\n", U_COLOR_RED);
            return 1;
        }
        return 0;
    }
    struct MariFSRequest req = {
        .buf = NULL, .name = name, .name_len = (uint8_t)u_strlen(name),
        .parent_inode = parent, .buffer_size = 0, .is_directory = false
    };
    if (user_syscall(SYS_DELETE, (uintptr_t)&req, 0, 0) != 0) {
        u_puts_color("error: remove failed\n", U_COLOR_RED);
        return 1;
    }
    return 0;
}
