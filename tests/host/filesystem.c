/* Real filesystem implementation, real serialized disk bytes, hosted storage. */
#define _POSIX_C_SOURCE 200809L
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <errno.h>

#define read ext2_read
#define write ext2_write
#define delete ext2_delete
#include "header/filesystem/ext2.h"
#undef read
#undef write
#undef delete

static uint8_t storage[4194304];
static bool io_error;
static bool fail_reads;
static bool fail_writes;
static bool sticky_write_failure;
static long fail_read_after = -1, fail_write_after = -1;
static size_t checks;
static unsigned long disk_reads, disk_writes;
static const char *output_dir;

#define CHECK(expr) do { ++checks; if (!(expr)) { \
    fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #expr); \
    exit(EXIT_FAILURE); } } while (0)

void read_blocks(void *ptr, uint32_t lba, uint8_t count) {
    bool injected = fail_read_after == 0;
    if (fail_read_after >= 0) --fail_read_after;
    io_error = fail_reads || !ptr || count == 0 || lba >= 8192 ||
               (uint32_t)count > 8192 - lba || injected;
    if (io_error) return;
    memcpy(ptr, storage + (size_t)lba * 512, (size_t)count * 512);
    ++disk_reads;
}

void write_blocks(const void *ptr, uint32_t lba, uint8_t count) {
    bool injected = fail_write_after == 0;
    if (fail_write_after >= 0) --fail_write_after;
    /* Model a device which changes half a sector before reporting failure. */
    if (injected && ptr && lba < 8192)
        memcpy(storage + (size_t)lba * 512, ptr, 256);
    if (injected && sticky_write_failure) fail_writes = true;
    io_error = fail_writes || !ptr || count == 0 || lba >= 8192 ||
               (uint32_t)count > 8192 - lba || injected;
    if (io_error) return;
    memcpy(storage + (size_t)lba * 512, ptr, (size_t)count * 512);
    ++disk_writes;
}

bool disk_has_error(void) { return io_error; }

static uint16_t u16(const uint8_t *p) {
    return (uint16_t)p[0] | (uint16_t)((uint16_t)p[1] << 8);
}
static uint32_t u32(const uint8_t *p) {
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 |
           (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}
static size_t inode_offset(uint32_t number) {
    CHECK(number >= 1 && number <= 896);
    uint32_t local = (number - 1) % 112;
    uint32_t group = (number - 1) / 112;
    uint32_t table = group ? group * 1024 + 2 : 5;
    return (size_t)(table + local / 7) * 512 + (local % 7) * 70;
}
static struct EXT2Inode inode_at(uint32_t number) {
    struct EXT2Inode node;
    memcpy(&node, storage + inode_offset(number), sizeof(node));
    return node;
}
static uint32_t block_at(const struct EXT2Inode *node, uint32_t index) {
    uint32_t result;
    if (index < 12) result = node->i_block[index];
    else if (index < 140) {
        CHECK(node->i_block[12] > 0 && node->i_block[12] < 8192);
        result = u32(storage + node->i_block[12] * 512 + (index - 12) * 4);
    } else {
        CHECK(node->i_block[13] > 0 && node->i_block[13] < 8192);
        uint32_t inner = u32(storage + node->i_block[13] * 512 +
                             ((index - 140) / 128) * 4);
        CHECK(inner > 0 && inner < 8192);
        result = u32(storage + inner * 512 + ((index - 140) % 128) * 4);
    }
    CHECK(result > 0 && result < 8192);
    return result;
}
static uint32_t lookup(uint32_t parent, const char *name) {
    struct EXT2Inode node = inode_at(parent);
    size_t name_length = strlen(name);
    for (uint32_t i = 0; i < (node.i_size + 511) / 512; ++i) {
        uint8_t *block = storage + block_at(&node, i) * 512;
        for (size_t offset = 0; offset < 512;) {
            uint16_t record = u16(block + offset + 4);
            uint16_t length = u16(block + offset + 6);
            CHECK(record >= 12 && record % 4 == 0 && record <= 512 - offset);
            CHECK(length <= record - 9);
            if (u32(block + offset) != 0 && length == name_length &&
                memcmp(block + offset + 9, name, length) == 0)
                return u32(block + offset);
            offset += record;
        }
    }
    return 0;
}
static struct EXT2DriverRequest request(uint32_t parent, char *name,
                                       void *buf, uint32_t size) {
    struct EXT2DriverRequest r = {
        .buf = buf, .name = name, .name_len = (uint8_t)strlen(name),
        .parent_inode = parent, .buffer_size = size, .is_directory = false
    };
    return r;
}
static int8_t create(uint32_t parent, char *name, void *buf, uint32_t size) {
    struct EXT2DriverRequest r = request(parent, name, buf, size);
    return ext2_write(&r);
}
static int8_t create_directory(uint32_t parent, char *name) {
    struct EXT2DriverRequest r = request(parent, name, NULL, 0);
    r.is_directory = true;
    return ext2_write(&r);
}
static int8_t remove_entry(uint32_t parent, char *name) {
    return ext2_delete(request(parent, name, NULL, 0));
}
static int8_t remove_directory(uint32_t parent, char *name) {
    struct EXT2DriverRequest r = request(parent, name, NULL, 0);
    r.is_directory = true;
    return ext2_delete(r);
}
static void fresh(void) {
    memset(storage, 0, sizeof(storage));
    fail_reads = false;
    fail_writes = false;
    io_error = false;
    initialize_filesystem_ext2();
    CHECK(filesystem_ext2_is_ready());
    CHECK(!is_empty_storage());
    CHECK(u16(storage + 552) == 0xEF53);
    CHECK(u32(storage + 512) == 896);
    CHECK(lookup(1, ".") == 1);
    CHECK(lookup(1, "..") == 1);
}
static uint8_t *snapshot(void) {
    uint8_t *result = malloc(sizeof(storage));
    CHECK(result != NULL);
    memcpy(result, storage, sizeof(storage));
    return result;
}
static void save_image(const char *name) {
    char path[1024];
    int length = snprintf(path, sizeof(path), "%s/%s.bin", output_dir, name);
    CHECK(length > 0 && (size_t)length < sizeof(path));
    FILE *file = fopen(path, "wbx");
    if (!file) fprintf(stderr, "Cannot create new artifact %s: %s\n", path, strerror(errno));
    CHECK(file != NULL);
    CHECK(fwrite(storage, 1, sizeof(storage), file) == sizeof(storage));
    CHECK(fclose(file) == 0);
}
static void pattern(uint8_t *buffer, size_t size, uint32_t salt) {
    uint32_t state = salt | 1;
    for (size_t i = 0; i < size; ++i) {
        state ^= state << 13; state ^= state >> 17; state ^= state << 5;
        buffer[i] = (uint8_t)(state ^ (uint32_t)i);
    }
}
static void verify_file(uint32_t parent, char *name,
                        const uint8_t *expected, uint32_t size) {
    uint8_t *guarded = malloc((size_t)size + 32);
    CHECK(guarded != NULL);
    memset(guarded, 0xA7, (size_t)size + 32);
    CHECK(ext2_read(request(parent, name, guarded + 16, size)) == 0);
    CHECK(memcmp(guarded + 16, expected, size) == 0);
    for (unsigned i = 0; i < 16; ++i) {
        CHECK(guarded[i] == 0xA7);
        CHECK(guarded[size + 16 + i] == 0xA7);
    }
    memset(guarded, 0xA7, (size_t)size + 32);
    CHECK(ext2_read(request(parent, name, guarded + 16, size - 1)) == 2);
    for (size_t i = 0; i < (size_t)size + 32; ++i) CHECK(guarded[i] == 0xA7);
    free(guarded);
}
static void basic_and_errors(void) {
    fresh();
    save_image("fresh");
    uint8_t contents[] = {0, 1, 2, 0xFF, 0x80, 0, 42};
    CHECK(create(1, "file", contents, sizeof(contents)) == 0);
    uint32_t file = lookup(1, "file");
    CHECK(file != 0);
    verify_file(1, "file", contents, sizeof(contents));
    CHECK(create_directory(1, "dir") == 0);
    uint32_t dir = lookup(1, "dir");
    CHECK(dir > 1 && dir != file);
    CHECK(lookup(dir, ".") == dir && lookup(dir, "..") == 1);
    CHECK(create_directory(dir, "nested") == 0);
    uint32_t nested = lookup(dir, "nested");
    CHECK(lookup(nested, ".") == nested && lookup(nested, "..") == dir);
    CHECK(create(nested, "bytes", contents, sizeof(contents)) == 0);
    verify_file(nested, "bytes", contents, sizeof(contents));
    CHECK(create(1, "empty", NULL, 0) == 0);
    CHECK(lookup(1, "empty") != 0);
    CHECK(ext2_read(request(1, "empty", NULL, 0)) == 0);
    save_image("empty-file");
    CHECK(remove_entry(1, "empty") == 0);

    uint8_t result[1024];
    struct EXT2DriverRequest r = request(1, "dir", result, sizeof(result));
    CHECK(ext2_read(r) == 1);
    CHECK(read_directory(&r) == 0);
    struct EXT2Inode returned;
    memcpy(&returned, result, sizeof(returned));
    CHECK(returned.i_mode == EXT2_S_IFDIR);
    CHECK(returned.i_block[0] == inode_at(dir).i_block[0]);
    r = request(dir, "..", result, sizeof(result));
    CHECK(read_directory(&r) == 0);
    CHECK(memcmp(result, storage + inode_offset(1), sizeof(struct EXT2Inode)) == 0);
    r = request(1, "dir", result, sizeof(struct EXT2Inode) - 1);
    memset(result, 0x5A, sizeof(result));
    CHECK(read_directory(&r) == -1);
    for (size_t i = 0; i < sizeof(result); ++i) CHECK(result[i] == 0x5A);
    r = request(1, "file", result, sizeof(result));
    CHECK(read_directory(&r) == 1);
    r = request(1, "absent", result, sizeof(result));
    CHECK(ext2_read(r) == 3);
    CHECK(read_directory(&r) == 2);
    CHECK(remove_entry(1, "absent") == 1);
    CHECK(create(1, "file", NULL, 0) == 1);
    CHECK(create(1, "dir", contents, sizeof(contents)) == 1);
    CHECK(remove_entry(1, "dir") == 1); /* Wrong selector per kit API. */
    CHECK(remove_directory(1, "file") == 1);
    CHECK(remove_directory(1, "dir") == 2);
    CHECK(remove_entry(1, ".") == -1);
    CHECK(remove_entry(1, "..") == -1);
    CHECK(create(1, ".", NULL, 0) == -1);
    CHECK(create(1, "..", NULL, 0) == -1);
    uint32_t invalid[] = {0, 897, 0xFFFFFFFFu, file, 896};
    for (size_t i = 0; i < sizeof(invalid) / sizeof(invalid[0]); ++i) {
        r = request(invalid[i], "x", result, sizeof(result));
        CHECK(ext2_read(r) == 4);
        CHECK(read_directory(&r) == 3);
        CHECK(ext2_write(&r) == 2);
        CHECK(ext2_delete(r) == 3);
    }
    r = request(1, "", result, sizeof(result));
    CHECK(ext2_read(r) == -1);
    CHECK(read_directory(&r) == -1);
    CHECK(ext2_write(&r) == -1);
    CHECK(ext2_delete(r) == -1);
    r = request(1, "bad/name", result, sizeof(result));
    CHECK(ext2_write(&r) == -1);
    r = request(1, "null", NULL, 7);
    CHECK(ext2_write(&r) == -1);
    r = request(1, "file", NULL, sizeof(contents));
    CHECK(ext2_read(r) == -1);

    uint8_t *before = snapshot();
    initialize_filesystem_ext2();
    CHECK(filesystem_ext2_is_ready());
    CHECK(memcmp(before, storage, sizeof(storage)) == 0);
    free(before);
    verify_file(nested, "bytes", contents, sizeof(contents));
    save_image("nested");
    CHECK(remove_entry(nested, "bytes") == 0);
    CHECK(remove_directory(dir, "nested") == 0);
    CHECK(remove_directory(1, "dir") == 0);
    CHECK(remove_entry(1, "file") == 0);
    save_image("deleted");
    puts("PASS basic CRUD, statuses, nested directories, protected names, reload");
}
static void boundaries_and_fragmentation(void) {
    fresh();
    const uint32_t sizes[] = {1, 511, 512, 513, 1023, 1024, 1025, 2047,
        2048, 2049, 6143, 6144, 6145, 71679, 71680, 71681, 150001};
    for (size_t i = 0; i < sizeof(sizes) / sizeof(sizes[0]); ++i) {
        uint8_t *data = malloc(sizes[i]);
        CHECK(data != NULL);
        pattern(data, sizes[i], (uint32_t)i + 123);
        char name[32];
        snprintf(name, sizeof(name), "size-%u", sizes[i]);
        CHECK(create(1, name, data, sizes[i]) == 0);
        verify_file(1, name, data, sizes[i]);
        struct EXT2Inode node = inode_at(lookup(1, name));
        CHECK(node.i_size == sizes[i]);
        uint32_t blocks = (sizes[i] + 511) / 512;
        uint32_t pointers = blocks > 12 ? 1 : 0;
        if (blocks > 140) pointers += 1 + (blocks - 140 + 127) / 128;
        CHECK(node.i_blocks == blocks + pointers);
        if (sizes[i] > 71680) CHECK(node.i_block[13] != 0);
        CHECK(node.i_block[14] == 0);
        uint32_t last = block_at(&node, blocks - 1);
        if (sizes[i] % 512) {
            for (uint32_t j = sizes[i] % 512; j < 512; ++j)
                CHECK(storage[last * 512 + j] == 0);
        }
        free(data);
    }
    save_image("boundaries");
    fresh();
    uint8_t data[1536]; pattern(data, sizeof(data), 2026);
    CHECK(create(1, "a", data, sizeof(data)) == 0);
    CHECK(create(1, "b", data, sizeof(data)) == 0);
    CHECK(create(1, "c", data, sizeof(data)) == 0);
    uint32_t bnumber = lookup(1, "b");
    struct EXT2Inode old = inode_at(bnumber);
    CHECK(remove_entry(1, "b") == 0);
    CHECK(create(1, "d", data, 1024) == 0);
    struct EXT2Inode replacement = inode_at(lookup(1, "d"));
    CHECK(lookup(1, "d") == bnumber);
    CHECK(replacement.i_block[0] == old.i_block[0]);
    CHECK(replacement.i_block[1] == old.i_block[1]);
    CHECK(create(1, "e", data, 1024) == 0);
    replacement = inode_at(lookup(1, "e"));
    CHECK(replacement.i_block[0] == old.i_block[2]);
    verify_file(1, "a", data, sizeof(data));
    verify_file(1, "c", data, sizeof(data));
    verify_file(1, "d", data, 1024);
    verify_file(1, "e", data, 1024);
    save_image("fragmented");
    puts("PASS byte boundaries, single/double indirection, First Fit fragmentation/reuse");
}
static void directory_growth(void) {
    fresh();
    CHECK(create_directory(1, "many") == 0);
    uint32_t many = lookup(1, "many");
    uint8_t value = 0xCC;
    for (unsigned i = 0; i < 180; ++i) {
        char name[64]; snprintf(name, sizeof(name), "child-%03u-long-record-name", i);
        CHECK(create(many, name, &value, 1) == 0);
    }
    CHECK(inode_at(many).i_size > 6144);
    CHECK(inode_at(many).i_block[12] != 0);
    for (unsigned i = 0; i < 180; i += 3) {
        char name[64]; snprintf(name, sizeof(name), "child-%03u-long-record-name", i);
        CHECK(remove_entry(many, name) == 0);
    }
    CHECK(remove_directory(1, "many") == 2);
    for (unsigned i = 0; i < 180; ++i) {
        char name[64]; snprintf(name, sizeof(name), "child-%03u-long-record-name", i);
        if (i % 3) verify_file(many, name, &value, 1);
        else CHECK(lookup(many, name) == 0);
    }
    save_image("directory-growth");
    for (unsigned i = 0; i < 180; ++i) if (i % 3) {
        char name[64]; snprintf(name, sizeof(name), "child-%03u-long-record-name", i);
        CHECK(remove_entry(many, name) == 0);
    }
    CHECK(remove_directory(1, "many") == 0);
    save_image("directory-growth-deleted");
    puts("PASS multiblock/indirect directory growth, holes, nonempty rejection, cleanup");
}
static void exhaustion(void) {
    fresh();
    uint8_t value = 0x42;
    for (unsigned i = 0; i < 895; ++i) {
        char name[24]; snprintf(name, sizeof(name), "inode-%03u", i);
        CHECK(create(1, name, &value, 1) == 0);
    }
    CHECK(u32(storage + 512 + 16) == 0);
    uint8_t *before = snapshot();
    CHECK(create(1, "no-inode", &value, 1) == -1);
    CHECK(memcmp(before, storage, sizeof(storage)) == 0);
    free(before);
    save_image("inode-exhausted");
    uint32_t number = lookup(1, "inode-442");
    CHECK(remove_entry(1, "inode-442") == 0);
    CHECK(create(1, "inode-reused", &value, 1) == 0);
    CHECK(lookup(1, "inode-reused") == number);
    save_image("inode-reused");

    fresh();
    uint32_t size = 4194304u - 131072u;
    uint8_t *large = malloc(4194304);
    CHECK(large != NULL);
    pattern(large, 4194304, 0xBAFF);
    before = snapshot();
    CHECK(create(1, "too-big", large, 4194304) == -1);
    CHECK(memcmp(before, storage, sizeof(storage)) == 0);
    free(before);
    CHECK(create(1, "large", large, size) == 0);
    verify_file(1, "large", large, size);
    unsigned fillers = 0;
    for (; fillers < 100; ++fillers) {
        char name[24]; snprintf(name, sizeof(name), "fill-%02u", fillers);
        before = snapshot();
        int8_t result = create(1, name, &value, 1);
        if (result != 0) {
            CHECK(result == -1);
            CHECK(memcmp(before, storage, sizeof(storage)) == 0);
            free(before);
            break;
        }
        free(before);
    }
    CHECK(fillers > 0 && fillers < 100);
    save_image("block-exhausted");
    CHECK(remove_entry(1, "fill-00") == 0);
    CHECK(create(1, "reused", &value, 1) == 0);
    verify_file(1, "large", large, size);
    CHECK(remove_entry(1, "large") == 0);
    CHECK(create(1, "large-again", large, size) == 0);
    verify_file(1, "large-again", large, size);
    save_image("block-reused");
    free(large);
    puts("PASS inode/block exhaustion, byte-identical rejected writes, complete reuse");
}
static void maximum_names_and_double_directory(void) {
    fresh();
    CHECK(create_directory(1, "double") == 0);
    uint32_t directory = lookup(1, "double");
    uint8_t value = 0xE3;
    for (unsigned index = 0; index < 150; ++index) {
        char name[256];
        memset(name, 'x', 255);
        char prefix[8]; snprintf(prefix, sizeof(prefix), "%03u-", index);
        memcpy(name, prefix, 4); name[255] = 0;
        CHECK(create(directory, name, &value, 1) == 0);
        verify_file(directory, name, &value, 1);
    }
    CHECK(inode_at(directory).i_size > 71680);
    CHECK(inode_at(directory).i_block[13] != 0);
    uint8_t *before = snapshot();
    initialize_filesystem_ext2();
    CHECK(filesystem_ext2_is_ready());
    CHECK(memcmp(before, storage, sizeof(storage)) == 0);
    free(before);
    save_image("directory-double");
    for (unsigned index = 0; index < 150; ++index) {
        char name[256];
        memset(name, 'x', 255);
        char prefix[8]; snprintf(prefix, sizeof(prefix), "%03u-", index);
        memcpy(name, prefix, 4); name[255] = 0;
        CHECK(remove_entry(directory, name) == 0);
    }
    CHECK(remove_directory(1, "double") == 0);
    save_image("directory-double-deleted");
    char nonterminated[3] = {'r', 'a', 'w'};
    struct EXT2DriverRequest r = {.buf = &value, .name = nonterminated,
        .name_len = 3, .parent_inode = 1, .buffer_size = 1, .is_directory = false};
    CHECK(ext2_write(&r) == 0);
    value = 0;
    CHECK(ext2_read(r) == 0 && value == 0xE3);
    r.is_directory = false;
    CHECK(ext2_delete(r) == 0);
    CHECK(read_directory(NULL) == -1);
    CHECK(ext2_write(NULL) == -1);
    puts("PASS 255-byte names, double-indirect directories, counted names, null requests");
}
static void corrupt_links(void) {
    fresh();
    uint8_t payload = 0x66;
    CHECK(create(1, "data", &payload, sizeof(payload)) == 0);
    uint32_t rootblock = inode_at(1).i_block[0];
    uint8_t original = storage[rootblock * 512 + 4];
    storage[rootblock * 512 + 4] = 0;
    storage[rootblock * 512 + 5] = 0;
    CHECK(ext2_read(request(1, "data", &payload, 1)) == 4);
    CHECK(ext2_write(&(struct EXT2DriverRequest){
        .buf = &payload, .name = "new", .name_len = 3,
        .parent_inode = 1, .buffer_size = 1}) == 2);
    storage[rootblock * 512 + 4] = original;
    storage[rootblock * 512 + 5] = 0;
    initialize_filesystem_ext2();
    CHECK(filesystem_ext2_is_ready());
    fail_writes = true;
    CHECK(create(1, "failed-write", &payload, 1) == -1);
    CHECK(!filesystem_ext2_is_ready());
    fail_writes = false;
    initialize_filesystem_ext2();
    CHECK(filesystem_ext2_is_ready());
    puts("PASS malformed directory records and fail-closed disk-write errors");
}
static void directory_space_reuse(void) {
    fresh();
    uint8_t value = 0x42;
    char a[152], b[152], c[152], larger[252];
    memset(a, 'a', 151); a[151] = 0;
    memset(b, 'b', 151); b[151] = 0;
    memset(c, 'c', 151); c[151] = 0;
    memset(larger, 'x', 251); larger[251] = 0;
    CHECK(create(1, a, &value, 1) == 0);
    CHECK(create(1, b, &value, 1) == 0);
    CHECK(create(1, c, &value, 1) == 0);
    CHECK(inode_at(1).i_size == 512);
    CHECK(remove_entry(1, b) == 0);
    CHECK(remove_entry(1, a) == 0);
    uint32_t free_before = u32(storage + 524);
    CHECK(create(1, larger, &value, 1) == 0);
    CHECK(inode_at(1).i_size == 512);
    CHECK(u32(storage + 524) + 1 == free_before);
    verify_file(1, c, &value, 1);
    verify_file(1, larger, &value, 1);
    puts("PASS adjacent directory space reused without an extra block");
}

static void failed_operation_rollback(void) {
    fresh();
    uint8_t payload = 0xA7;
    fail_writes = true;
    CHECK(create(1, "io-error", &payload, 1) == -1);
    CHECK(!filesystem_ext2_is_ready());
    fail_writes = false;
    initialize_filesystem_ext2();
    CHECK(filesystem_ext2_is_ready());
    puts("PASS disk write failures are reported without claiming rollback");
}

static void format_failure_and_retry(void) {
    memset(storage, 0, sizeof(storage));
    fail_write_after = 0;
    initialize_filesystem_ext2();
    CHECK(!filesystem_ext2_is_ready());
    fail_write_after = -1;
    initialize_filesystem_ext2();
    CHECK(filesystem_ext2_is_ready());
    puts("PASS failed format can be retried after the disk becomes writable");
}

static void repeated_cycles_and_counted_names(void) {
    fresh();
    uint8_t data[2049]; pattern(data, sizeof(data), 991);
    CHECK(create_directory(1, "scope") == 0);
    uint32_t scope = lookup(1, "scope");
    CHECK(create(1, "name", data, 2048) == 0);
    CHECK(create(scope, "name", data + 1, 2048) == 0);
    CHECK(create(1, "names", data, 1) == 0);
    verify_file(1, "name", data, 2048);
    verify_file(scope, "name", data + 1, 2048);
    uint32_t blocks = u32(storage + 524), inodes = u32(storage + 528);
    for (unsigned i = 0; i < 128; ++i) {
        CHECK(create(scope, "cycle", data, i % 2 ? 2049 : 512) == 0);
        verify_file(scope, "cycle", data, i % 2 ? 2049 : 512);
        CHECK(remove_entry(scope, "cycle") == 0);
        CHECK(u32(storage + 524) == blocks && u32(storage + 528) == inodes);
    }
    uint8_t *before = snapshot();
    char embedded_null[] = {'a', 0, 'b'};
    struct EXT2DriverRequest r = {.name = embedded_null, .name_len = 3,
        .parent_inode = 1, .buf = data, .buffer_size = 1};
    CHECK(ext2_write(&r) == -1);
    r = request(1, "huge", data, UINT32_MAX);
    CHECK(ext2_write(&r) == -1);
    CHECK(memcmp(before, storage, sizeof(storage)) == 0);
    free(before);
    initialize_filesystem_ext2();
    CHECK(filesystem_ext2_is_ready());
    puts("PASS repeated cycles, same name in different parents, prefix names, overflow");
}
static void corruption_and_foreign_storage(void) {
    fresh();
    uint8_t value = 11;
    CHECK(create(1, "data", &value, 1) == 0);
    fail_reads = true;
    CHECK(ext2_read(request(1, "data", &value, 1)) == -1);
    CHECK(!filesystem_ext2_is_ready());
    fail_reads = false;
    initialize_filesystem_ext2();
    CHECK(filesystem_ext2_is_ready());
    fail_reads = true;
    initialize_filesystem_ext2();
    CHECK(!filesystem_ext2_is_ready());
    fail_reads = false;
    initialize_filesystem_ext2();
    CHECK(filesystem_ext2_is_ready());
    memset(storage, 0xA5, sizeof(storage));
    initialize_filesystem_ext2();
    CHECK(filesystem_ext2_is_ready());
    CHECK(!is_empty_storage());
    CHECK(lookup(1, ".") == 1 && lookup(1, "..") == 1);
    puts("PASS read failure handling and signature-mismatch formatting");
}
static void mount_metadata_guards(void) {
    /* Serialized kit layout, independent of the driver's in-memory state.
     * Every case retains the signature and changes only one metadata byte. */
    const size_t offsets[] = {
        512 + 24, /* s_first_ino */
        512 + 20, /* s_first_data_block */
        512 + 32, /* s_frags_per_group */
        512 + 8,  /* s_r_blocks_count */
        512 + 12, /* superblock free block count */
        512 + 16, /* superblock free inode count */
        512 + 42, 512 + 43, /* configured preallocation */
        1024 + 12, 1024 + 14, /* group free counts */
        1024 + 16, /* allocated directory count */
        3 * 512, /* reserved block bitmap bit */
        3 * 512 + 4, /* data block bitmap bit, inconsistent with free count */
        4 * 512, /* root inode bitmap bit */
        4 * 512 + 1, /* inode bitmap bit, inconsistent with free count */
        5 * 512 + 2, /* root i_size alignment */
        5 * 512 + 6, /* root i_blocks */
        21 * 512 + 4, /* root '.' record length */
        21 * 512 + 12, /* root '..' inode */
    };
    for (size_t i = 0; i < sizeof(offsets) / sizeof(offsets[0]); ++i) {
        fresh();
        storage[offsets[i]] ^= 1;
        uint8_t *before = snapshot();
        unsigned long writes_before = disk_writes;
        initialize_filesystem_ext2();
        if (filesystem_ext2_is_ready())
            fprintf(stderr, "Unexpected mount of corrupt metadata at byte %zu\n", offsets[i]);
        CHECK(!filesystem_ext2_is_ready());
        CHECK(create(1, "must-not-write", before, 1) == -1);
        CHECK(disk_writes == writes_before);
        CHECK(memcmp(before, storage, sizeof(storage)) == 0);
        free(before);
    }
    fresh();
    puts("PASS signed metadata corruption refused without changing disk bytes");
}
static void directory_enumeration_and_move(void) {
    fresh();
    uint8_t payload[] = {0, 1, 2, 255, 128, 0, 42};
    CHECK(create_directory(1, "A") == 0);
    CHECK(create_directory(1, "B") == 0);
    uint32_t a = lookup(1, "A"), b = lookup(1, "B");
    CHECK(create_directory(a, "inner") == 0);
    uint32_t inner = lookup(a, "inner");
    CHECK(create(inner, "file", payload, sizeof(payload)) == 0);
    struct EXT2DirectoryItem item;
    CHECK(ext2_list(1, 0, &item) == 0 && item.inode == a && item.name_len == 1 && item.name[0] == 'A');
    CHECK(ext2_list(1, 1, &item) == 0 && item.inode == b);
    CHECK(ext2_list(1, 2, &item) == 1);
    CHECK(ext2_list(0, 0, &item) == -1 && ext2_list(1, 0, NULL) == -1);
    CHECK(ext2_lookup(request(1, "A", NULL, 0), &item) == 0 && item.file_type == EXT2_FT_DIR);
    CHECK(ext2_lookup(request(1, "absent", NULL, 0), &item) == 1);
    CHECK(ext2_move(request(a, "inner", NULL, 0), b, "moved", 5) == 0);
    CHECK(lookup(a, "inner") == 0 && lookup(b, "moved") == inner && lookup(inner, "..") == b);
    CHECK(ext2_move(request(inner, "file", NULL, 0), inner, "renamed", 7) == 0);
    verify_file(inner, "renamed", payload, sizeof(payload));
    CHECK(create(a, "taken", payload, sizeof(payload)) == 0);
    uint8_t *before = snapshot();
    CHECK(ext2_move(request(a, "taken", NULL, 0), inner, "renamed", 7) == 2);
    CHECK(ext2_move(request(1, "B", NULL, 0), inner, "cycle", 5) == -1);
    CHECK(ext2_move(request(1, ".", NULL, 0), a, "root", 4) == -1);
    CHECK(ext2_move(request(1, "absent", NULL, 0), a, "x", 1) == 1);
    CHECK(memcmp(before, storage, sizeof(storage)) == 0);
    free(before);
    CHECK(create(1, "long", payload, sizeof(payload)) == 0);
    char long_name[256]; memset(long_name, 'n', 255); long_name[255] = 0;
    CHECK(ext2_move(request(1, "long", NULL, 0), 1, long_name, 255) == 0);
    CHECK(ext2_move(request(1, long_name, NULL, 0), 1, "short", 5) == 0);
    verify_file(1, "short", payload, sizeof(payload));
    CHECK(remove_entry(1, "short") == 0);
    initialize_filesystem_ext2();
    CHECK(filesystem_ext2_is_ready() && lookup(inner, "..") == b);
    verify_file(inner, "renamed", payload, sizeof(payload));
    save_image("moves");
    puts("PASS directory enumeration, file/folder move, dotdot, cycles, long rename, restart");
}
int main(int argc, char **argv) {
    if (argc != 2) {
        fprintf(stderr, "Usage: %s NEW_ARTIFACT_DIRECTORY\n", argv[0]);
        return 2;
    }
    output_dir = argv[1];
    if (mkdir(output_dir, 0755) != 0) {
        fprintf(stderr, "Refusing existing/uncreatable artifact directory %s: %s\n",
                output_dir, strerror(errno));
        return 2;
    }
    CHECK(sizeof(struct EXT2Superblock) == 44);
    CHECK(sizeof(struct EXT2Inode) == 70);
    CHECK(sizeof(struct EXT2DirectoryEntry) == 9);
    CHECK(sizeof(struct EXT2BlockGroupDescriptor) == 32);
    mount_metadata_guards();
    basic_and_errors();
    boundaries_and_fragmentation();
    directory_growth();
    exhaustion();
    maximum_names_and_double_directory();
    directory_space_reuse();
    failed_operation_rollback();
    format_failure_and_retry();
    repeated_cycles_and_counted_names();
    corrupt_links();
    corruption_and_foreign_storage();
    directory_enumeration_and_move();
    printf("PASS hosted filesystem: %zu checks, %lu sector reads, %lu sector writes\n",
           checks, disk_reads, disk_writes);
    return 0;
}
