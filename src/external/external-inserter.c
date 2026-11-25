#define _POSIX_C_SOURCE 200809L
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <stdbool.h>
#include <string.h>
#include <errno.h>
#include <dirent.h>
#include <sys/stat.h>

#include "header/filesystem/marifs.h"

static uint8_t storage[MARIFS_DISK_BYTES];
static bool io_error = false;
static bool replace_flag = false;

void read_blocks(void *ptr, uint32_t lba, uint8_t count) {
    io_error = !ptr || !count || lba >= MARIFS_TOTAL_BLOCKS || count > MARIFS_TOTAL_BLOCKS - lba;
    if (!io_error)
        memcpy(ptr, storage + (size_t)lba * BLOCK_SIZE, (size_t)count * BLOCK_SIZE);
}

void write_blocks(const void *ptr, uint32_t lba, uint8_t count) {
    io_error = !ptr || !count || lba >= MARIFS_TOTAL_BLOCKS || count > MARIFS_TOTAL_BLOCKS - lba;
    if (!io_error)
        memcpy(storage + (size_t)lba * BLOCK_SIZE, ptr, (size_t)count * BLOCK_SIZE);
}

bool disk_has_error(void) { return io_error; }

/*
 * Resolves a target destination inside the mounted MariFS image, accepting either
 * a numeric parent entry ID or an absolute path like `/bin`. Walks path segments
 * and creates any missing intermediate directories automatically (`mkdir -p`).
 */
static bool ensure_dir_path(const char *dir_path, uint32_t *out_parent) {
    uint32_t cur = MARIFS_ROOT_ID;
    if (!dir_path || !dir_path[0] || strcmp(dir_path, "/") == 0 || strcmp(dir_path, "1") == 0) {
        *out_parent = MARIFS_ROOT_ID;
        return true;
    }
    /* Support numeric parent inode OR absolute path like /bin or /etc */
    if (dir_path[0] != '/') {
        char *end = NULL;
        unsigned long val = strtoul(dir_path, &end, 10);
        if (end && *end == '\0' && val >= MARIFS_ROOT_ID && val < MARIFS_MAX_ENTRIES) {
            struct MariFSRequest check = {
                .buf = NULL, .name = ".", .name_len = 1,
                .parent_inode = (uint32_t)val, .buffer_size = 0, .is_directory = true,
            };
            struct MariFSDirItem dir_item;
            if (marifs_lookup(check, &dir_item) == 0 && dir_item.file_type == FS_FT_DIR) {
                *out_parent = (uint32_t)val;
                return true;
            }
            return false;
        }
    }
    const char *p = dir_path;
    while (*p == '/') ++p;
    while (*p) {
        const char *s = p;
        while (*p && *p != '/') ++p;
        size_t len = (size_t)(p - s);
        if (len == 0 || len > MARIFS_MAX_NAME_LEN) return false;
        char seg[64];
        memcpy(seg, s, len);
        seg[len] = '\0';
        struct MariFSRequest req = {
            .buf = NULL, .name = seg, .name_len = (uint8_t)len,
            .parent_inode = cur, .buffer_size = 0, .is_directory = true,
        };
        struct MariFSDirItem item;
        if (marifs_lookup(req, &item) != 0) {
            if (marifs_write(&req) != 0 || marifs_lookup(req, &item) != 0)
                return false;
        }
        if (item.file_type != FS_FT_DIR) return false;
        cur = item.inode;
        while (*p == '/') ++p;
    }
    *out_parent = cur;
    return true;
}

/*
 * Recursively imports a host regular file or directory tree into the in-memory
 * 64 MiB MariFS disk image. Supports `-f` replacement of existing files, writes
 * file contents via `marifs_write`, and immediately reads them back to verify
 * byte-for-byte integrity before flushing the image to disk.
 */
static bool insert_path(const char *path, uint32_t parent, const char *name) {
    struct stat st;
    size_t len = strlen(name);
    if (!len || len > MARIFS_MAX_NAME_LEN || lstat(path, &st) != 0 ||
        (!S_ISREG(st.st_mode) && !S_ISDIR(st.st_mode))) {
        fprintf(stderr, "inserter: invalid file, directory or name: %s\n", path);
        return false;
    }
    struct MariFSRequest req = {
        .buf = NULL, .name = (char *)name, .name_len = (uint8_t)len,
        .parent_inode = parent, .buffer_size = 0, .is_directory = S_ISDIR(st.st_mode),
    };
    struct MariFSDirItem existing;
    int found = marifs_lookup(req, &existing);
    if (found < 0 || (found == 0 && !replace_flag)) {
        fprintf(stderr, "inserter: invalid parent or duplicate name: %s\n", name);
        return false;
    }
    if (req.is_directory) {
        if (found == 0 && existing.file_type != FS_FT_DIR) return false;
        if (found != 0 && marifs_write(&req) != 0) return false;
        if (marifs_lookup(req, &existing) != 0) return false;
        DIR *folder = opendir(path);
        if (!folder) return false;
        bool ok = true;
        struct dirent *entry;
        while ((entry = readdir(folder)) != NULL) {
            if (!strcmp(entry->d_name, ".") || !strcmp(entry->d_name, "..")) continue;
            size_t bytes = strlen(path) + strlen(entry->d_name) + 2;
            char *child = malloc(bytes);
            if (!child) { ok = false; break; }
            snprintf(child, bytes, "%s/%s", path, entry->d_name);
            ok = insert_path(child, existing.inode, entry->d_name);
            free(child);
            if (!ok) break;
        }
        closedir(folder);
        return ok;
    }
    if (st.st_size < 0 || (uint64_t)st.st_size > MARIFS_DISK_BYTES) return false;
    uint32_t size = (uint32_t)st.st_size;
    uint8_t *data = malloc(size ? size : 1);
    if (!data) return false;
    FILE *fp = fopen(path, "rb");
    if (!fp) { free(data); return false; }
    bool ok = fread(data, 1, size, fp) == size && !ferror(fp);
    fclose(fp);

    req.buf = data;
    req.buffer_size = size;
    if (ok && found == 0) {
        if (existing.file_type != FS_FT_REG_FILE || marifs_delete(req) != 0)
            ok = false;
    }
    if (ok) ok = (marifs_write(&req) == 0);
    if (ok && size > 0) {
        uint8_t *verify = malloc(size);
        if (!verify) ok = false;
        else {
            req.buf = verify;
            ok = (marifs_read(req) == 0 && memcmp(verify, data, size) == 0);
            free(verify);
        }
    }
    free(data);
    return ok;
}

int main(int argc, char **argv) {
    int first = 1;
    if (argc > 1 && !strcmp(argv[1], "-f")) { replace_flag = true; ++first; }
    if (argc - first != 3) {
        fprintf(stderr, "Usage: inserter [-f] <file-or-dir> <parent_id_or_path> <image>\n");
        return 2;
    }
    FILE *image = fopen(argv[first + 2], "r+b");
    if (!image) { perror("inserter: open image"); return 1; }
    bool valid = fread(storage, 1, sizeof(storage), image) == sizeof(storage) &&
                 fgetc(image) == EOF && !ferror(image);
    if (!valid) {
        fclose(image);
        fprintf(stderr, "inserter: image must be exactly 64 MiB (MariFS)\n");
        return 1;
    }
    marifs_initialize();
    uint32_t parent = MARIFS_ROOT_ID;
    bool ok = marifs_is_ready() && ensure_dir_path(argv[first + 1], &parent);
    if (ok) {
        char *path = strdup(argv[first]);
        size_t len = strlen(path);
        while (len > 1 && path[len - 1] == '/') path[--len] = '\0';
        char *name = strrchr(path, '/');
        name = name ? name + 1 : path;
        ok = insert_path(path, parent, name);
        free(path);
    }
    if (ok) {
        ok = fseek(image, 0, SEEK_SET) == 0 &&
             fwrite(storage, 1, sizeof(storage), image) == sizeof(storage) &&
             fflush(image) == 0;
    }
    if (fclose(image) != 0) ok = false;
    puts(ok ? "MariFS write success; contents verified" : "MariFS insertion failed");
    return ok ? 0 : 1;
}
