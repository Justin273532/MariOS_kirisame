#define _POSIX_C_SOURCE 200809L
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <stdbool.h>
#include <string.h>
#include <errno.h>
#include <dirent.h>
#include <sys/stat.h>
#define read ext2_read
#define write ext2_write
#define delete ext2_delete
#include "header/filesystem/ext2.h"
#undef read
#undef write
#undef delete

static uint8_t storage[DISK_SPACE];
static bool io_error, replace;
void read_blocks(void *ptr, uint32_t lba, uint8_t count) {
    io_error = !ptr || !count || lba >= DISK_SPACE / BLOCK_SIZE || count > DISK_SPACE / BLOCK_SIZE - lba;
    if (!io_error) memcpy(ptr, storage + (size_t)lba * BLOCK_SIZE, (size_t)count * BLOCK_SIZE);
}
void write_blocks(const void *ptr, uint32_t lba, uint8_t count) {
    io_error = !ptr || !count || lba >= DISK_SPACE / BLOCK_SIZE || count > DISK_SPACE / BLOCK_SIZE - lba;
    if (!io_error) memcpy(storage + (size_t)lba * BLOCK_SIZE, ptr, (size_t)count * BLOCK_SIZE);
}
bool disk_has_error(void) { return io_error; }

static bool insert(const char *path, uint32_t parent, const char *name) {
    struct stat status;
    size_t length = strlen(name);
    if (!length || length > 255 || lstat(path, &status) != 0 ||
        (!S_ISREG(status.st_mode) && !S_ISDIR(status.st_mode))) {
        fprintf(stderr, "inserter: invalid file, directory or name: %s\n", path);
        return false;
    }
    struct EXT2DriverRequest request = {.name = (char *)name, .name_len = (uint8_t)length,
        .parent_inode = parent, .is_directory = S_ISDIR(status.st_mode)};
    struct EXT2DirectoryItem existing;
    int found = ext2_lookup(request, &existing);
    if (found < 0 || (found == 0 && !replace)) {
        fprintf(stderr, "inserter: invalid parent or duplicate name: %s\n", name);
        return false;
    }
    if (request.is_directory) {
        if (found == 0 && existing.file_type != EXT2_FT_DIR) return false;
        if (found != 0 && ext2_write(&request) != 0) return false;
        if (ext2_lookup(request, &existing) != 0) return false;
        DIR *folder = opendir(path);
        if (!folder) return false;
        bool success = true;
        struct dirent *entry;
        for (;;) {
            errno = 0;
            entry = readdir(folder);
            if (!entry) { if (errno) success = false; break; }
            if (!strcmp(entry->d_name, ".") || !strcmp(entry->d_name, "..")) continue;
            size_t bytes = strlen(path) + strlen(entry->d_name) + 2;
            char *child = malloc(bytes);
            if (!child) { success = false; break; }
            snprintf(child, bytes, "%s/%s", path, entry->d_name);
            success = insert(child, existing.inode, entry->d_name);
            free(child);
            if (!success) break;
        }
        if (closedir(folder) != 0) success = false;
        return success;
    }
    if (status.st_size < 0 || (uint64_t)status.st_size > DISK_SPACE) return false;
    uint32_t size = (uint32_t)status.st_size;
    uint8_t *data = malloc(size ? size : 1);
    if (!data) return false;
    FILE *input = fopen(path, "rb");
    if (!input) { free(data); return false; }
    bool success = fread(data, 1, size, input) == size && fgetc(input) == EOF && !ferror(input);
    if (fclose(input) != 0) success = false;
    request.buf = data;
    request.buffer_size = size;
    if (success && found == 0) {
        if (existing.file_type != EXT2_FT_REG_FILE || ext2_delete(request) != 0) success = false;
    }
    if (success) success = ext2_write(&request) == 0;
    if (success) {
        uint8_t *copy = malloc(size ? size : 1);
        if (!copy) success = false;
        else {
            request.buf = copy;
            success = ext2_read(request) == 0 && memcmp(copy, data, size) == 0;
            free(copy);
        }
    }
    free(data);
    return success;
}
int main(int argc, char **argv) {
    int first = 1;
    if (argc > 1 && !strcmp(argv[1], "-f")) { replace = true; ++first; }
    if (argc - first != 3) {
        fprintf(stderr, "Usage: inserter [-f] <file-or-directory> <parent_inode> <image>\n");
        return 2;
    }
    char *end;
    errno = 0;
    unsigned long parent = strtoul(argv[first + 1], &end, 10);
    if (errno || *end || parent < 1 || parent > INODES_PER_GROUP * GROUPS_COUNT) return 2;
    FILE *image = fopen(argv[first + 2], "r+b");
    if (!image) { perror("inserter: open image"); return 1; }
    bool valid = fread(storage, 1, sizeof(storage), image) == sizeof(storage) &&
        fgetc(image) == EOF && !ferror(image);
    if (!valid) { fclose(image); fprintf(stderr, "inserter: image must be exactly 4 MiB\n"); return 1; }
    initialize_filesystem_ext2();
    char *path = strdup(argv[first]);
    if (!path) { fclose(image); return 1; }
    size_t length = strlen(path);
    while (length > 1 && path[length - 1] == '/') path[--length] = 0;
    char *name = strrchr(path, '/');
    name = name ? name + 1 : path;
    bool success = filesystem_ext2_is_ready() && insert(path, (uint32_t)parent, name);
    free(path);
    /* Failed operations only touched the memory copy, including refused mounts. */
    if (success) {
        success = fseek(image, 0, SEEK_SET) == 0 &&
            fwrite(storage, 1, sizeof(storage), image) == sizeof(storage) && fflush(image) == 0;
    }
    if (fclose(image) != 0) success = false;
    puts(success ? "Write success; contents verified" : "Insertion failed");
    return success ? 0 : 1;
}
