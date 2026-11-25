#include "user/lib/userlib.h"

static int copy_file_by_id(uint32_t src_inode, uint32_t src_size, uint32_t dst_parent, const char *dst_name) {
    uint8_t *buf = (uint8_t *)umalloc(src_size ? src_size : 1u);
    if (!buf) return -1;
    if (src_size > 0) {
        struct UserFSReadOffsetReq rreq = { .offset = 0, .buf = buf, .length = src_size };
        if (user_syscall(SYS_FS_READ_OFFSET, src_inode, (uintptr_t)&rreq, 0) != (int32_t)src_size) {
            ufree(buf);
            return -1;
        }
    }
    int32_t rc = u_fs_write_file(dst_parent, dst_name, buf, src_size, false);
    ufree(buf);
    return rc == 0 ? 0 : -1;
}

/*
 * Recursively duplicates a directory subtree in MariFS (`cp -r`). Creates the
 * destination folder, enumerates every child via `u_fs_list`, and copies nested
 * subdirectories or files down to a maximum nesting depth of 32.
 */
static int copy_dir_recursive(uint32_t src_dir, uint32_t dst_parent, const char *dst_name, uint32_t depth) {
    if (depth > 32u) return -1;
    struct MariFSRequest mk = {
        .buf = NULL, .name = (char *)dst_name, .name_len = (uint8_t)u_strlen(dst_name),
        .parent_inode = dst_parent, .buffer_size = 0, .is_directory = true
    };
    if (user_syscall(SYS_WRITE, (uintptr_t)&mk, 0, 0) != 0)
        return -1;
    struct MariFSDirItem dst_dir;
    if (u_fs_lookup(dst_parent, dst_name, &dst_dir) != 0)
        return -1;

    struct MariFSDirItem child;
    for (uint32_t idx = 0; u_fs_list(src_dir, idx, &child) == 0; ++idx) {
        if (child.file_type == FS_FT_DIR) {
            if (copy_dir_recursive(child.inode, dst_dir.inode, child.name, depth + 1u) != 0)
                return -1;
        } else {
            if (copy_file_by_id(child.inode, child.size, dst_dir.inode, child.name) != 0)
                return -1;
        }
    }
    return 0;
}

int main(int argc, char **argv) {
    bool recursive = false;
    int argi = 1;
    if (argi < argc && (u_streq(argv[argi], "-r") || u_streq(argv[argi], "-R"))) {
        recursive = true;
        ++argi;
    }
    if (argc - argi != 2) {
        u_puts_color("usage: cp [-r] <source> <destination>\n", U_COLOR_RED);
        return 1;
    }
    uint32_t cwd = (uint32_t)user_syscall(SYS_GET_CWD, 0, 0, 0);
    struct MariFSDirItem src;
    if (u_fs_resolve(cwd, argv[argi], &src) != 0) {
        u_puts_color("error: source not found\n", U_COLOR_RED);
        return 1;
    }

    uint32_t dst_parent = 0;
    char dst_name[256];
    struct MariFSDirItem existing;
    if (u_fs_resolve(cwd, argv[argi + 1], &existing) == 0 && existing.file_type == FS_FT_DIR) {
        dst_parent = existing.inode;
        memcpy(dst_name, src.name, src.name_len + 1u);
    } else if (u_fs_parent_path(cwd, argv[argi + 1], &dst_parent, dst_name) != 0) {
        u_puts_color("error: invalid destination\n", U_COLOR_RED);
        return 1;
    }

    if (src.file_type == FS_FT_DIR) {
        if (!recursive) {
            u_puts_color("error: source is a directory (use cp -r)\n", U_COLOR_RED);
            return 1;
        }
        if (copy_dir_recursive(src.inode, dst_parent, dst_name, 0) != 0) {
            u_puts_color("error: recursive copy failed\n", U_COLOR_RED);
            return 1;
        }
        return 0;
    }

    if (copy_file_by_id(src.inode, src.size, dst_parent, dst_name) != 0) {
        u_puts_color("error: copy failed\n", U_COLOR_RED);
        return 1;
    }
    return 0;
}
