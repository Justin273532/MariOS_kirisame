#include <stdint.h>
#include <stdbool.h>
#include "header/stdlib/string.h"
#include "header/filesystem/ext2.h"

#define TOTAL_BLOCKS (DISK_SPACE / BLOCK_SIZE)
#define TOTAL_INODES (INODES_PER_GROUP * GROUPS_COUNT)
#define POINTERS_PER_BLOCK (BLOCK_SIZE / sizeof(uint32_t))
#define DIRECT_BLOCKS 12u
#define SINGLE_BLOCKS POINTERS_PER_BLOCK
#define DOUBLE_BLOCKS (POINTERS_PER_BLOCK * POINTERS_PER_BLOCK)
#define TRIPLE_BLOCKS (DOUBLE_BLOCKS * POINTERS_PER_BLOCK)
#define SINGLE_END (DIRECT_BLOCKS + SINGLE_BLOCKS)
#define DOUBLE_END (SINGLE_END + DOUBLE_BLOCKS)
#define TRIPLE_END (DOUBLE_END + TRIPLE_BLOCKS)
#define ROOT_INODE 1u
#define ROOT_PARENT ROOT_INODE
#define NO_DIRECTORY_OFFSET UINT16_MAX

const uint8_t fs_signature[BLOCK_SIZE] = {
    'C', 'o', 'u', 'r', 's', 'e', ' ', ' ', ' ', ' ', ' ', ' ', ' ', ' ', ' ', ' ',
    'D', 'e', 's', 'i', 'g', 'n', 'e', 'd', ' ', 'b', 'y', ' ', ' ', ' ', ' ', ' ',
    'L', 'a', 'b', ' ', 'S', 'i', 's', 't', 'e', 'r', ' ', 'I', 'T', 'B', ' ', ' ',
    'M', 'a', 'd', 'e', ' ', 'w', 'i', 't', 'h', ' ', '<', '3', ' ', ' ', ' ', ' ',
    '-', '-', '-', '-', '-', '-', '-', '-', '-', '-', '-', '2', '0', '2', '5', '\n',
    [BLOCK_SIZE - 2] = 'O', [BLOCK_SIZE - 1] = 'k',
};

static struct EXT2Superblock superblock;
static struct EXT2BlockGroupDescriptorTable groups;
static struct BlockBuffer block_maps[GROUPS_COUNT];
static struct BlockBuffer inode_maps[GROUPS_COUNT];
static bool ready;
static bool io_failed;

struct DirectoryLocation {
    uint32_t block;
    uint16_t offset;
    uint16_t previous;
    struct EXT2DirectoryEntry entry;
};

struct DirectorySlot {
    bool found;
    bool split;
    uint32_t block;
    uint16_t offset;
};

_Static_assert(sizeof(struct EXT2Superblock) == 44, "superblock layout");
_Static_assert(sizeof(struct EXT2BlockGroupDescriptor) == 32, "group descriptor layout");
_Static_assert(sizeof(struct EXT2Inode) == 70, "inode layout");
_Static_assert(sizeof(struct EXT2DirectoryEntry) == 9, "directory entry layout");
_Static_assert(GROUPS_COUNT == 8, "filesystem group count");
_Static_assert(BLOCKS_PER_GROUP == 1024, "filesystem blocks per group");
_Static_assert(INODES_PER_TABLE == 7, "filesystem inodes per table block");

static bool read_block(uint32_t block, struct BlockBuffer *buffer) {
    if (block >= TOTAL_BLOCKS || buffer == 0 || io_failed) return false;
    read_blocks(buffer, block, 1);
    if (disk_has_error()) {
        io_failed = true;
        ready = false;
        return false;
    }
    return true;
}

static bool write_block(uint32_t block, const struct BlockBuffer *buffer) {
    if (block >= TOTAL_BLOCKS || buffer == 0 || io_failed) return false;
    write_blocks(buffer, block, 1);
    if (disk_has_error()) {
        io_failed = true;
        ready = false;
        return false;
    }
    return true;
}

static bool bit_get(const struct BlockBuffer *map, uint32_t index) {
    return (map->buf[index / 8] & (uint8_t)(1u << (index % 8))) != 0;
}

static void bit_set(struct BlockBuffer *map, uint32_t index, bool value) {
    uint8_t mask = (uint8_t)(1u << (index % 8));
    if (value) map->buf[index / 8] |= mask;
    else map->buf[index / 8] &= (uint8_t)~mask;
}

static uint32_t metadata_blocks(uint32_t group) {
    return group == 0 ? 21u : 18u;
}

static uint32_t block_group(uint32_t block) {
    return block / BLOCKS_PER_GROUP;
}

static uint32_t block_local(uint32_t block) {
    return block % BLOCKS_PER_GROUP;
}

static bool data_block_allocated(uint32_t block) {
    if (block >= TOTAL_BLOCKS) return false;
    uint32_t group = block_group(block);
    uint32_t local = block_local(block);
    return local >= metadata_blocks(group) && bit_get(&block_maps[group], local);
}

static uint32_t allocate_block_from(uint32_t start_group) {
    uint32_t origin = start_group < GROUPS_COUNT ? start_group : 0u;
    for (uint32_t offset = 0; offset < GROUPS_COUNT; ++offset) {
        uint32_t group = (origin + offset) % GROUPS_COUNT;
        if (groups.table[group].bg_free_blocks_count == 0) continue;
        uint32_t start = group * BLOCKS_PER_GROUP + metadata_blocks(group);
        uint32_t end = (group + 1) * BLOCKS_PER_GROUP;
        for (uint32_t block = start; block < end; ++block) {
            uint32_t local = block_local(block);
            if (!bit_get(&block_maps[group], local)) {
                bit_set(&block_maps[group], local, true);
                --groups.table[group].bg_free_blocks_count;
                --superblock.s_free_blocks_count;
                return block;
            }
        }
    }
    return 0;
}

static uint32_t allocate_block(void) {
    return allocate_block_from(0);
}

static bool release_block(uint32_t block) {
    if (!data_block_allocated(block)) return false;
    uint32_t group = block_group(block);
    bit_set(&block_maps[group], block_local(block), false);
    ++groups.table[group].bg_free_blocks_count;
    ++superblock.s_free_blocks_count;
    return true;
}

static uint32_t allocate_inode(void) {
    for (uint32_t group = 0; group < GROUPS_COUNT; ++group) {
        if (groups.table[group].bg_free_inodes_count == 0) continue;
        for (uint32_t local = 0; local < INODES_PER_GROUP; ++local) {
            if (!bit_get(&inode_maps[group], local)) {
                bit_set(&inode_maps[group], local, true);
                --groups.table[group].bg_free_inodes_count;
                --superblock.s_free_inodes_count;
                return group * INODES_PER_GROUP + local + 1;
            }
        }
    }
    return 0;
}

static bool release_inode(uint32_t inode) {
    if (inode == 0 || inode > TOTAL_INODES) return false;
    uint32_t group = inode_to_bgd(inode);
    uint32_t local = inode_to_local(inode);
    if (!bit_get(&inode_maps[group], local)) return false;
    bit_set(&inode_maps[group], local, false);
    ++groups.table[group].bg_free_inodes_count;
    ++superblock.s_free_inodes_count;
    return true;
}

static uint32_t data_blocks_for_size(uint32_t size) {
    return size / BLOCK_SIZE + (size % BLOCK_SIZE != 0);
}

static uint32_t pointer_blocks_for(uint32_t data_blocks) {
    uint32_t count = 0;
    if (data_blocks > DIRECT_BLOCKS) {
        ++count;
        if (data_blocks > SINGLE_END) {
            uint32_t double_data = data_blocks - SINGLE_END;
            ++count;
            count += (double_data + POINTERS_PER_BLOCK - 1) / POINTERS_PER_BLOCK;
            if (data_blocks > DOUBLE_END) {
                uint32_t triple_data = data_blocks - DOUBLE_END;
                ++count;
                count += (triple_data + DOUBLE_BLOCKS - 1) / DOUBLE_BLOCKS;
                count += (triple_data + POINTERS_PER_BLOCK - 1) / POINTERS_PER_BLOCK;
            }
        }
    }
    return count;
}

static uint32_t total_blocks_for(uint32_t data_blocks) {
    return data_blocks + pointer_blocks_for(data_blocks);
}

static bool write_inode(uint32_t inode, const struct EXT2Inode *node) {
    if (inode == 0 || inode > TOTAL_INODES || node == 0) return false;
    uint32_t group = inode_to_bgd(inode);
    uint32_t local = inode_to_local(inode);
    if (!bit_get(&inode_maps[group], local)) return false;
    uint32_t table_block = groups.table[group].bg_inode_table + local / INODES_PER_TABLE;
    struct BlockBuffer buffer;
    if (!read_block(table_block, &buffer)) return false;
    memcpy(buffer.buf + (local % INODES_PER_TABLE) * INODE_SIZE, node, INODE_SIZE);
    return write_block(table_block, &buffer);
}

static bool read_inode(uint32_t inode, struct EXT2Inode *node) {
    if (inode == 0 || inode > TOTAL_INODES || node == 0) return false;
    uint32_t group = inode_to_bgd(inode);
    uint32_t local = inode_to_local(inode);
    if (!bit_get(&inode_maps[group], local)) return false;
    uint32_t table_block = groups.table[group].bg_inode_table + local / INODES_PER_TABLE;
    struct BlockBuffer buffer;
    if (!read_block(table_block, &buffer)) return false;
    memcpy(node, buffer.buf + (local % INODES_PER_TABLE) * INODE_SIZE, INODE_SIZE);
    uint16_t type = node->i_mode & 0xF000u;
    return type == EXT2_S_IFREG || type == EXT2_S_IFDIR;
}

static bool persist_metadata(void) {
    struct BlockBuffer buffer;
    for (uint32_t group = 0; group < GROUPS_COUNT; ++group) {
        if (!write_block(groups.table[group].bg_block_bitmap, &block_maps[group]) ||
            !write_block(groups.table[group].bg_inode_bitmap, &inode_maps[group]))
            return false;
    }
    memset(&buffer, 0, sizeof(buffer));
    memcpy(buffer.buf, &groups, sizeof(groups));
    if (!write_block(2, &buffer)) return false;
    memset(&buffer, 0, sizeof(buffer));
    memcpy(buffer.buf, &superblock, sizeof(superblock));
    return write_block(1, &buffer);
}

static bool allocate_zero_block(uint32_t *block) {
    struct BlockBuffer buffer;
    *block = allocate_block();
    if (*block == 0) return false;
    memset(&buffer, 0, sizeof(buffer));
    return write_block(*block, &buffer);
}

/*
 * Attaches `data_block` at logical block `index` inside a single-, double-, or
 * triple-indirect pointer tree (`depth` 1..3). Allocates and zeroes intermediate
 * pointer blocks on demand, writes the leaf pointer slot, and updates `i_blocks`.
 */
static bool append_indirect(struct EXT2Inode *node, uint32_t index,
                            uint32_t depth, uint32_t data_block) {
    uint32_t indices[3];
    uint32_t relative;
    if (depth == 1) {
        relative = index - DIRECT_BLOCKS;
        indices[0] = relative;
    } else if (depth == 2) {
        relative = index - SINGLE_END;
        indices[0] = relative / POINTERS_PER_BLOCK;
        indices[1] = relative % POINTERS_PER_BLOCK;
    } else {
        relative = index - DOUBLE_END;
        indices[0] = relative / DOUBLE_BLOCKS;
        indices[1] = relative / POINTERS_PER_BLOCK % POINTERS_PER_BLOCK;
        indices[2] = relative % POINTERS_PER_BLOCK;
    }

    uint32_t root_index = 11 + depth;
    if (node->i_block[root_index] == 0) {
        uint32_t new_root;
        if (!allocate_zero_block(&new_root)) return false;
        node->i_block[root_index] = new_root;
    }
    uint32_t pointer_block = node->i_block[root_index];
    for (uint32_t level = 0; level < depth; ++level) {
        if (!data_block_allocated(pointer_block)) return false;
        uint32_t pointers[POINTERS_PER_BLOCK];
        struct BlockBuffer buffer;
        if (!read_block(pointer_block, &buffer)) return false;
        memcpy(pointers, buffer.buf, sizeof(pointers));
        uint32_t slot = indices[level];
        if (slot >= POINTERS_PER_BLOCK) return false;
        if (level + 1 == depth) {
            if (pointers[slot] != 0) return false;
            pointers[slot] = data_block;
            memcpy(buffer.buf, pointers, sizeof(pointers));
            if (!write_block(pointer_block, &buffer)) return false;
        } else {
            if (pointers[slot] == 0) {
                if (!allocate_zero_block(&pointers[slot])) return false;
                memcpy(buffer.buf, pointers, sizeof(pointers));
                if (!write_block(pointer_block, &buffer)) return false;
            }
            pointer_block = pointers[slot];
        }
    }
    node->i_blocks = total_blocks_for(index + 1);
    return true;
}

static bool append_data_block(struct EXT2Inode *node, uint32_t index, uint32_t block) {
    if (index < DIRECT_BLOCKS) {
        if (node->i_block[index] != 0) return false;
        node->i_block[index] = block;
        node->i_blocks = total_blocks_for(index + 1);
        return true;
    }
    if (index < SINGLE_END) return append_indirect(node, index, 1, block);
    if (index < DOUBLE_END) return append_indirect(node, index, 2, block);
    if (index < TRIPLE_END) return append_indirect(node, index, 3, block);
    return false;
}

/*
 * Walks an EXT2 indirect pointer tree of `depth` (1=single, 2=double, 3=triple)
 * from `root` to translate a relative logical block `index` into its allocated
 * physical block number, validating every hop against the block bitmap.
 */
static bool resolve_indirect(uint32_t root, uint32_t depth,
                             uint32_t index, uint32_t *result) {
    uint32_t pointer_block = root;
    for (uint32_t level = 0; level < depth; ++level) {
        if (!data_block_allocated(pointer_block)) return false;
        uint32_t pointers[POINTERS_PER_BLOCK];
        struct BlockBuffer buffer;
        if (!read_block(pointer_block, &buffer)) return false;
        memcpy(pointers, buffer.buf, sizeof(pointers));
        uint32_t slot;
        if (depth == 1) slot = index;
        else if (depth == 2)
            slot = level == 0 ? index / POINTERS_PER_BLOCK : index % POINTERS_PER_BLOCK;
        else if (level == 0) slot = index / DOUBLE_BLOCKS;
        else if (level == 1) slot = index / POINTERS_PER_BLOCK % POINTERS_PER_BLOCK;
        else slot = index % POINTERS_PER_BLOCK;
        if (slot >= POINTERS_PER_BLOCK || pointers[slot] == 0) return false;
        pointer_block = pointers[slot];
    }
    if (!data_block_allocated(pointer_block)) return false;
    *result = pointer_block;
    return true;
}

static bool resolve_data_block(const struct EXT2Inode *node, uint32_t index,
                               uint32_t *result) {
    uint32_t count = data_blocks_for_size(node->i_size);
    if (index >= count || index >= TRIPLE_END) return false;
    if (index < DIRECT_BLOCKS) {
        *result = node->i_block[index];
        return data_block_allocated(*result);
    }
    if (index < SINGLE_END)
        return resolve_indirect(node->i_block[12], 1,
                                index - DIRECT_BLOCKS, result);
    if (index < DOUBLE_END)
        return resolve_indirect(node->i_block[13], 2,
                                index - SINGLE_END, result);
    return resolve_indirect(node->i_block[14], 3,
                            index - DOUBLE_END, result);
}

uint16_t get_entry_record_len(uint8_t name_len) {
    return (uint16_t)((sizeof(struct EXT2DirectoryEntry) + name_len + 3u) & ~3u);
}

char *get_entry_name(void *entry) {
    return (char *)entry + sizeof(struct EXT2DirectoryEntry);
}

struct EXT2DirectoryEntry *get_directory_entry(void *ptr, uint32_t offset) {
    return (struct EXT2DirectoryEntry *)((uint8_t *)ptr + offset);
}

struct EXT2DirectoryEntry *get_next_directory_entry(struct EXT2DirectoryEntry *entry) {
    return get_directory_entry(entry, entry->rec_len);
}

uint32_t get_dir_first_child_offset(void *ptr) {
    if (ptr == 0) return 0;
    struct EXT2DirectoryEntry first, second;
    memcpy(&first, ptr, sizeof(first));
    if (first.rec_len < 12 || first.rec_len > BLOCK_SIZE - 12) return 0;
    memcpy(&second, (uint8_t *)ptr + first.rec_len, sizeof(second));
    if (second.rec_len < 12 || second.rec_len > BLOCK_SIZE - first.rec_len) return 0;
    return first.rec_len + second.rec_len;
}

static bool valid_name(const char *name, uint32_t length, bool allow_reserved) {
    if (name == 0 || length == 0 || length > 255) return false;
    for (uint32_t index = 0; index < length; ++index)
        if (name[index] == '\0' || name[index] == '/') return false;
    if (!allow_reserved && name[0] == '.' &&
        (length == 1 || (length == 2 && name[1] == '.')))
        return false;
    return true;
}

static bool same_name(const char *left, uint32_t left_length,
                      const char *right, uint32_t right_length) {
    return left_length == right_length && memcmp(left, right, left_length) == 0;
}

static void set_entry(uint8_t *block, uint32_t offset, uint32_t inode,
                      uint16_t record_length, const char *name,
                      uint16_t name_length, uint8_t file_type) {
    struct EXT2DirectoryEntry entry = {
        .inode = inode,
        .rec_len = record_length,
        .name_len = name_length,
        .file_type = file_type,
    };
    memset(block + offset, 0, record_length);
    memcpy(block + offset, &entry, sizeof(entry));
    if (name_length != 0)
        memcpy(block + offset + sizeof(entry), name, name_length);
}

static bool initialize_directory_block(uint32_t block, uint32_t inode,
                                       uint32_t parent_inode) {
    struct BlockBuffer buffer;
    memset(&buffer, 0, sizeof(buffer));
    set_entry(buffer.buf, 0, inode, 12, ".", 1, EXT2_FT_DIR);
    set_entry(buffer.buf, 12, parent_inode, 12, "..", 2, EXT2_FT_DIR);
    set_entry(buffer.buf, 24, 0, BLOCK_SIZE - 24, 0, 0, EXT2_FT_UNKNOWN);
    return write_block(block, &buffer);
}

static bool valid_directory(uint32_t inode, struct EXT2Inode *node) {
    return read_inode(inode, node) && (node->i_mode & 0xF000u) == EXT2_S_IFDIR &&
           node->i_size != 0 && node->i_size % BLOCK_SIZE == 0;
}

/*
 * Traverses every block of a directory inode while verifying structural integrity
 * (`.` at offset 0, `..` at offset 12, aligned `rec_len`, valid names). Can
 * simultaneously search for an existing `name` (`match`) and locate the first
 * reusable or splittable free slot (`slot`) big enough for insertion.
 */
static bool scan_directory(uint32_t inode, const struct EXT2Inode *node,
                           const char *name, uint32_t name_length,
                           struct DirectoryLocation *match, bool *found,
                           struct DirectorySlot *slot) {
    if (node == 0 || (node->i_mode & 0xF000u) != EXT2_S_IFDIR ||
        node->i_size == 0 || node->i_size % BLOCK_SIZE != 0)
        return false;
    if (found != 0) *found = false;
    if (slot != 0) slot->found = false;
    bool dot_seen = false;
    bool dotdot_seen = false;
    uint32_t blocks = data_blocks_for_size(node->i_size);
    uint32_t needed = name == 0 ? BLOCK_SIZE : get_entry_record_len((uint8_t)name_length);

    for (uint32_t logical = 0; logical < blocks; ++logical) {
        uint32_t physical;
        struct BlockBuffer buffer;
        if (!resolve_data_block(node, logical, &physical) ||
            !read_block(physical, &buffer))
            return false;
        uint32_t offset = 0;
        uint16_t previous = NO_DIRECTORY_OFFSET;
        while (offset < BLOCK_SIZE) {
            if (BLOCK_SIZE - offset < sizeof(struct EXT2DirectoryEntry)) return false;
            struct EXT2DirectoryEntry entry;
            memcpy(&entry, buffer.buf + offset, sizeof(entry));
            if (entry.rec_len < 12 || entry.rec_len % 4 != 0 ||
                entry.rec_len > BLOCK_SIZE - offset ||
                entry.name_len > entry.rec_len - sizeof(entry))
                return false;
            const char *entry_name = (const char *)(buffer.buf + offset + sizeof(entry));
            if (entry.inode == 0) {
                if (entry.name_len != 0 || entry.file_type != EXT2_FT_UNKNOWN)
                    return false;
                if (slot != 0 && !slot->found && entry.rec_len >= needed) {
                    slot->found = true;
                    slot->split = false;
                    slot->block = physical;
                    slot->offset = (uint16_t)offset;
                }
            } else {
                if (entry.inode > TOTAL_INODES ||
                    !valid_name(entry_name, entry.name_len, true) ||
                    (entry.file_type != EXT2_FT_DIR &&
                     entry.file_type != EXT2_FT_REG_FILE))
                    return false;
                bool is_dot = same_name(entry_name, entry.name_len, ".", 1);
                bool is_dotdot = same_name(entry_name, entry.name_len, "..", 2);
                if (is_dot) {
                    if (dot_seen || logical != 0 || offset != 0 ||
                        entry.inode != inode || entry.file_type != EXT2_FT_DIR)
                        return false;
                    dot_seen = true;
                } else if (is_dotdot) {
                    if (dotdot_seen || logical != 0 || offset != 12 ||
                        entry.file_type != EXT2_FT_DIR ||
                        (inode == ROOT_INODE && entry.inode != ROOT_PARENT))
                        return false;
                    dotdot_seen = true;
                }
                if (name != 0 &&
                    same_name(entry_name, entry.name_len, name, name_length)) {
                    if (found == 0 || *found) return false;
                    *found = true;
                    if (match != 0) {
                        match->block = physical;
                        match->offset = (uint16_t)offset;
                        match->previous = previous;
                        match->entry = entry;
                    }
                }
                uint32_t used = get_entry_record_len((uint8_t)entry.name_len);
                if (slot != 0 && !slot->found && entry.rec_len - used >= needed) {
                    slot->found = true;
                    slot->split = true;
                    slot->block = physical;
                    slot->offset = (uint16_t)offset;
                }
            }
            previous = (uint16_t)offset;
            offset += entry.rec_len;
        }
    }
    return dot_seen && dotdot_seen;
}

/*
 * Inserts a new directory entry into `parent`. Either splits/reuses an existing
 * free slot found by `scan_directory` (emitting a trailing free record if >=12 B
 * remain) or allocates and appends a brand-new 512-byte directory block.
 */
static bool insert_directory_entry(struct EXT2Inode *parent,
                                   uint32_t parent_inode,
                                   struct DirectorySlot *slot,
                                   uint32_t inode, const char *name,
                                   uint8_t name_length, uint8_t file_type) {
    struct BlockBuffer buffer;
    if (!slot->found) {
        uint32_t logical = data_blocks_for_size(parent->i_size);
        uint32_t block = allocate_block();
        if (block == 0 || !append_data_block(parent, logical, block)) return false;
        parent->i_size += BLOCK_SIZE;
        memset(&buffer, 0, sizeof(buffer));
        set_entry(buffer.buf, 0, inode, BLOCK_SIZE, name, name_length, file_type);
        return write_block(block, &buffer) && write_inode(parent_inode, parent);
    }

    if (!read_block(slot->block, &buffer)) return false;
    struct EXT2DirectoryEntry current;
    memcpy(&current, buffer.buf + slot->offset, sizeof(current));
    uint32_t offset = slot->offset;
    uint16_t available = current.rec_len;
    if (slot->split) {
        uint16_t used = (uint16_t)get_entry_record_len((uint8_t)current.name_len);
        current.rec_len = used;
        memcpy(buffer.buf + offset, &current, sizeof(current));
        offset += used;
        available -= used;
    }
    uint16_t entry_length = (uint16_t)get_entry_record_len(name_length);
    if (available - entry_length >= 12) {
        set_entry(buffer.buf, offset, inode, entry_length, name, name_length, file_type);
        set_entry(buffer.buf, offset + entry_length, 0,
                  available - entry_length, 0, 0, EXT2_FT_UNKNOWN);
    } else {
        set_entry(buffer.buf, offset, inode, available, name, name_length, file_type);
    }
    return write_block(slot->block, &buffer);
}

/*
 * Unlinks a directory entry at `location`. When the preceding entry is not `.`
 * or `..`, absorbs the removed record's `rec_len` into the previous entry and
 * zeroes the freed bytes; otherwise marks the slot's inode 0 so it stays reusable.
 */
static bool remove_directory_entry(const struct DirectoryLocation *location) {
    struct BlockBuffer buffer;
    if (!read_block(location->block, &buffer)) return false;
    if (location->previous != NO_DIRECTORY_OFFSET) {
        struct EXT2DirectoryEntry previous;
        memcpy(&previous, buffer.buf + location->previous, sizeof(previous));
        const char *previous_name =
            (const char *)(buffer.buf + location->previous + sizeof(previous));
        bool reserved = same_name(previous_name, previous.name_len, ".", 1) ||
                        same_name(previous_name, previous.name_len, "..", 2);
        if (!reserved) {
            previous.rec_len += location->entry.rec_len;
            memcpy(buffer.buf + location->previous, &previous, sizeof(previous));
            memset(buffer.buf + location->offset, 0, location->entry.rec_len);
        } else {
            set_entry(buffer.buf, location->offset, 0, location->entry.rec_len,
                      0, 0, EXT2_FT_UNKNOWN);
        }
    } else {
        set_entry(buffer.buf, location->offset, 0, location->entry.rec_len,
                  0, 0, EXT2_FT_UNKNOWN);
    }
    return write_block(location->block, &buffer);
}

bool is_directory_empty(uint32_t inode) {
    struct EXT2Inode node;
    if (!ready || !valid_directory(inode, &node) ||
        !scan_directory(inode, &node, 0, 0, 0, 0, 0))
        return false;
    for (uint32_t logical = 0; logical < data_blocks_for_size(node.i_size); ++logical) {
        uint32_t physical;
        struct BlockBuffer buffer;
        if (!resolve_data_block(&node, logical, &physical) ||
            !read_block(physical, &buffer))
            return false;
        for (uint32_t offset = 0; offset < BLOCK_SIZE;) {
            struct EXT2DirectoryEntry entry;
            memcpy(&entry, buffer.buf + offset, sizeof(entry));
            if (entry.inode != 0 &&
                !(logical == 0 && (offset == 0 || offset == 12)))
                return false;
            offset += entry.rec_len;
        }
    }
    return true;
}

/*
 * Recursively frees all leaf data blocks and intermediate pointer blocks under
 * an indirect root (`depth` 1..3) covering `data_count` logical blocks, then
 * releases the root pointer block itself back to the group block bitmap.
 */
static bool free_indirect_tree(uint32_t root, uint32_t depth,
                               uint32_t data_count) {
    if (root == 0 || depth == 0 || depth > 3) return false;
    uint32_t pointers[POINTERS_PER_BLOCK];
    struct BlockBuffer buffer;
    if (!data_block_allocated(root) || !read_block(root, &buffer)) return false;
    memcpy(pointers, buffer.buf, sizeof(pointers));
    uint32_t child_capacity = depth == 1 ? 1 :
        (depth == 2 ? POINTERS_PER_BLOCK : DOUBLE_BLOCKS);
    uint32_t children = (data_count + child_capacity - 1) / child_capacity;
    if (children > POINTERS_PER_BLOCK) return false;
    uint32_t remaining = data_count;
    for (uint32_t index = 0; index < children; ++index) {
        uint32_t amount = remaining > child_capacity ? child_capacity : remaining;
        if (depth == 1) {
            if (!release_block(pointers[index])) return false;
        } else if (!free_indirect_tree(pointers[index], depth - 1, amount)) {
            return false;
        }
        remaining -= amount;
    }
    if (!release_block(root)) return false;
    return true;
}

static bool free_node_blocks(const struct EXT2Inode *node) {
    uint32_t count = data_blocks_for_size(node->i_size);
    uint32_t direct = count > DIRECT_BLOCKS ? DIRECT_BLOCKS : count;
    for (uint32_t index = 0; index < direct; ++index)
        if (!release_block(node->i_block[index])) return false;
    if (count > DIRECT_BLOCKS) {
        uint32_t single = count - DIRECT_BLOCKS;
        if (single > SINGLE_BLOCKS) single = SINGLE_BLOCKS;
        if (!free_indirect_tree(node->i_block[12], 1, single)) return false;
    }
    if (count > SINGLE_END) {
        uint32_t doubly = count - SINGLE_END;
        if (doubly > DOUBLE_BLOCKS) doubly = DOUBLE_BLOCKS;
        if (!free_indirect_tree(node->i_block[13], 2, doubly)) return false;
    }
    if (count > DOUBLE_END &&
        !free_indirect_tree(node->i_block[14], 3, count - DOUBLE_END))
        return false;
    return true;
}

static bool free_inode(uint32_t inode, const struct EXT2Inode *node) {
    if (inode == ROOT_INODE || !free_node_blocks(node)) return false;
    struct EXT2Inode empty;
    memset(&empty, 0, sizeof(empty));
    if (!write_inode(inode, &empty) || !release_inode(inode)) return false;
    if ((node->i_mode & 0xF000u) == EXT2_S_IFDIR) {
        uint32_t group = inode_to_bgd(inode);
        if (groups.table[group].bg_used_dirs_count == 0) return false;
        --groups.table[group].bg_used_dirs_count;
    }
    return true;
}

uint32_t inode_to_bgd(uint32_t inode) {
    return inode > 0 && inode <= TOTAL_INODES ?
        (inode - 1) / INODES_PER_GROUP : GROUPS_COUNT;
}

uint32_t inode_to_local(uint32_t inode) {
    return inode > 0 && inode <= TOTAL_INODES ?
        (inode - 1) % INODES_PER_GROUP : INODES_PER_GROUP;
}

void sync_node(struct EXT2Inode *node, uint32_t inode) {
    if (ready && node != 0 && inode != 0 && inode <= TOTAL_INODES)
        (void)write_inode(inode, node);
}

bool filesystem_ext2_is_ready(void) {
    return ready;
}

bool is_empty_storage(void) {
    struct BlockBuffer buffer;
    if (!read_block(BOOT_SECTOR, &buffer)) return false;
    return memcmp(buffer.buf, fs_signature, BLOCK_SIZE) != 0;
}

static bool load_metadata(void) {
    struct BlockBuffer buffer;
    if (!read_block(1, &buffer)) return false;
    memcpy(&superblock, buffer.buf, sizeof(superblock));
    if (!read_block(2, &buffer)) return false;
    memcpy(&groups, buffer.buf, sizeof(groups));
    if (superblock.s_magic != EXT2_SUPER_MAGIC ||
        superblock.s_blocks_count != TOTAL_BLOCKS ||
        superblock.s_inodes_count != TOTAL_INODES ||
        superblock.s_blocks_per_group != BLOCKS_PER_GROUP ||
        superblock.s_inodes_per_group != INODES_PER_GROUP)
        return false;
    for (uint32_t group = 0; group < GROUPS_COUNT; ++group) {
        uint32_t base = group * BLOCKS_PER_GROUP;
        uint32_t bitmap = base + (group == 0 ? 3u : 0u);
        if (groups.table[group].bg_block_bitmap != bitmap ||
            groups.table[group].bg_inode_bitmap != bitmap + 1 ||
            groups.table[group].bg_inode_table != bitmap + 2 ||
            !read_block(bitmap, &block_maps[group]) ||
            !read_block(bitmap + 1, &inode_maps[group]))
            return false;
    }
    return true;
}

void create_ext2(void) {
    ready = false;
    io_failed = false;
    memset(&superblock, 0, sizeof(superblock));
    memset(&groups, 0, sizeof(groups));
    memset(block_maps, 0, sizeof(block_maps));
    memset(inode_maps, 0, sizeof(inode_maps));

    superblock.s_inodes_count = TOTAL_INODES;
    superblock.s_blocks_count = TOTAL_BLOCKS;
    superblock.s_first_data_block = 1;
    superblock.s_first_ino = ROOT_INODE;
    superblock.s_blocks_per_group = BLOCKS_PER_GROUP;
    superblock.s_frags_per_group = BLOCKS_PER_GROUP;
    superblock.s_inodes_per_group = INODES_PER_GROUP;
    superblock.s_magic = EXT2_SUPER_MAGIC;
    superblock.s_prealloc_blocks = 1;
    superblock.s_prealloc_dir_blocks = 1;

    for (uint32_t group = 0; group < GROUPS_COUNT; ++group) {
        uint32_t base = group * BLOCKS_PER_GROUP;
        uint32_t bitmap = base + (group == 0 ? 3u : 0u);
        groups.table[group].bg_block_bitmap = bitmap;
        groups.table[group].bg_inode_bitmap = bitmap + 1;
        groups.table[group].bg_inode_table = bitmap + 2;
        groups.table[group].bg_free_blocks_count =
            BLOCKS_PER_GROUP - metadata_blocks(group);
        groups.table[group].bg_free_inodes_count = INODES_PER_GROUP;
        superblock.s_free_blocks_count += groups.table[group].bg_free_blocks_count;
        superblock.s_free_inodes_count += INODES_PER_GROUP;
        for (uint32_t local = 0; local < metadata_blocks(group); ++local)
            bit_set(&block_maps[group], local, true);

        struct BlockBuffer zero;
        memset(&zero, 0, sizeof(zero));
        if (!write_block(bitmap, &block_maps[group]) ||
            !write_block(bitmap + 1, &inode_maps[group]))
            return;
        for (uint32_t index = 0; index < INODES_TABLE_BLOCK_COUNT; ++index)
            if (!write_block(bitmap + 2 + index, &zero)) return;
    }

    uint32_t root = allocate_inode();
    uint32_t root_block = allocate_block();
    if (root != ROOT_INODE || root_block == 0) return;
    struct EXT2Inode root_node;
    memset(&root_node, 0, sizeof(root_node));
    root_node.i_mode = EXT2_S_IFDIR;
    root_node.i_size = BLOCK_SIZE;
    root_node.i_blocks = 1;
    root_node.i_block[0] = root_block;
    groups.table[0].bg_used_dirs_count = 1;
    if (!initialize_directory_block(root_block, ROOT_INODE, ROOT_PARENT) ||
        !write_inode(ROOT_INODE, &root_node) ||
        !persist_metadata())
        return;

    struct BlockBuffer signature;
    memcpy(signature.buf, fs_signature, BLOCK_SIZE);
    if (!write_block(BOOT_SECTOR, &signature)) return;
    ready = true;
}

void initialize_filesystem_ext2(void) {
    ready = false;
    io_failed = false;
    if (is_empty_storage()) {
        create_ext2();
        return;
    }
    if (!load_metadata()) {
        ready = false;
        return;
    }
    struct EXT2Inode root;
    if (!read_inode(ROOT_INODE, &root) || (root.i_mode & 0xF000u) != EXT2_S_IFDIR) {
        ready = false;
        return;
    }
    ready = true;
}

int8_t read(struct EXT2DriverRequest request) {
    if (!ready || !valid_name(request.name, request.name_len, true)) return -1;
    struct EXT2Inode parent;
    if (!valid_directory(request.parent_inode, &parent))
        return io_failed ? -1 : 4;
    struct DirectoryLocation location;
    bool found = false;
    if (!scan_directory(request.parent_inode, &parent, request.name,
                        request.name_len, &location, &found, 0))
        return io_failed ? -1 : 4;
    if (!found) return 3;
    if (location.entry.file_type != EXT2_FT_REG_FILE) return 1;
    struct EXT2Inode node;
    if (!read_inode(location.entry.inode, &node)) return -1;
    if ((node.i_mode & 0xF000u) != EXT2_S_IFREG) return 1;
    if (request.buffer_size < node.i_size) return 2;
    if (node.i_size != 0 && request.buf == 0) return -1;

    uint32_t copied = 0;
    uint32_t data_count = data_blocks_for_size(node.i_size);
    for (uint32_t index = 0; index < data_count; ++index) {
        uint32_t block;
        struct BlockBuffer buffer;
        if (!resolve_data_block(&node, index, &block) ||
            !read_block(block, &buffer))
            return -1;
        uint32_t amount = node.i_size - copied;
        if (amount > BLOCK_SIZE) amount = BLOCK_SIZE;
        memcpy((uint8_t *)request.buf + copied, buffer.buf, amount);
        copied += amount;
    }
    return 0;
}

int8_t read_directory(struct EXT2DriverRequest *request) {
    if (!ready || request == 0 ||
        !valid_name(request->name, request->name_len, true))
        return -1;
    struct EXT2Inode parent;
    if (!valid_directory(request->parent_inode, &parent))
        return io_failed ? -1 : 3;
    struct DirectoryLocation location;
    bool found = false;
    if (!scan_directory(request->parent_inode, &parent, request->name,
                        request->name_len, &location, &found, 0))
        return io_failed ? -1 : 3;
    if (!found) return 2;
    if (location.entry.file_type != EXT2_FT_DIR) return 1;
    struct EXT2Inode node;
    if (!read_inode(location.entry.inode, &node)) return -1;
    if ((node.i_mode & 0xF000u) != EXT2_S_IFDIR) return 1;
    if (request->buf == 0 || request->buffer_size < sizeof(node)) return -1;
    memcpy(request->buf, &node, sizeof(node));
    return 0;
}

/*
 * Creates a new regular file or directory in EXT2. Scans the parent directory
 * for name collisions and a reusable slot, verifies free inode/block capacity
 * (including indirect pointer overhead), writes all data or `.`/`..` blocks,
 * links the entry into the parent, and flushes bitmaps, groups, and superblock.
 */
static int8_t write_request(struct EXT2DriverRequest *request) {
    if (!ready || request == 0 ||
        !valid_name(request->name, request->name_len, false))
        return -1;

    struct EXT2Inode parent;
    if (!valid_directory(request->parent_inode, &parent))
        return io_failed ? -1 : 2;
    bool found = false;
    struct DirectorySlot slot = {0};
    if (!scan_directory(request->parent_inode, &parent, request->name,
                        request->name_len, 0, &found, &slot))
        return io_failed ? -1 : 2;
    if (found) return 1;

    uint32_t size = request->is_directory ? BLOCK_SIZE : request->buffer_size;
    if (!request->is_directory && size != 0 && request->buf == 0) return -1;
    uint32_t data_count = data_blocks_for_size(size);
    if (data_count > TOTAL_BLOCKS || data_count >= TRIPLE_END) return -1;

    uint32_t needed = total_blocks_for(data_count);
    if (!slot.found) {
        uint32_t parent_blocks = data_blocks_for_size(parent.i_size);
        if (parent_blocks >= TRIPLE_END) return -1;
        needed += total_blocks_for(parent_blocks + 1) - total_blocks_for(parent_blocks);
    }
    if (superblock.s_free_inodes_count == 0 ||
        needed > superblock.s_free_blocks_count)
        return -1;

    uint32_t inode = allocate_inode();
    if (inode == 0) return -1;
    struct EXT2Inode node;
    memset(&node, 0, sizeof(node));
    node.i_mode = request->is_directory ? EXT2_S_IFDIR : EXT2_S_IFREG;
    node.i_size = size;

    uint32_t copied = 0;
    for (uint32_t index = 0; index < data_count; ++index) {
        uint32_t block = allocate_block();
        if (block == 0 || !append_data_block(&node, index, block)) {
            ready = false;
            return -1;
        }
        struct BlockBuffer buffer;
        memset(&buffer, 0, sizeof(buffer));
        if (request->is_directory) {
            if (!initialize_directory_block(block, inode, request->parent_inode))
                return -1;
        } else {
            uint32_t amount = size - copied;
            if (amount > BLOCK_SIZE) amount = BLOCK_SIZE;
            memcpy(buffer.buf, (const uint8_t *)request->buf + copied, amount);
            if (!write_block(block, &buffer)) return -1;
            copied += amount;
        }
    }

    if (!write_inode(inode, &node) ||
        !insert_directory_entry(&parent, request->parent_inode, &slot, inode,
                                request->name, request->name_len,
                                request->is_directory ? EXT2_FT_DIR : EXT2_FT_REG_FILE)) {
        ready = false;
        return -1;
    }
    if (request->is_directory)
        ++groups.table[inode_to_bgd(inode)].bg_used_dirs_count;
    return persist_metadata() ? 0 : -1;
}

int8_t write(struct EXT2DriverRequest *request) {
    return write_request(request);
}

static bool directory_empty_node(uint32_t inode, const struct EXT2Inode *node,
                                 bool *empty) {
    if (!scan_directory(inode, node, 0, 0, 0, 0, 0)) return false;
    *empty = true;
    for (uint32_t logical = 0; logical < data_blocks_for_size(node->i_size); ++logical) {
        uint32_t physical;
        struct BlockBuffer buffer;
        if (!resolve_data_block(node, logical, &physical) ||
            !read_block(physical, &buffer))
            return false;
        for (uint32_t offset = 0; offset < BLOCK_SIZE;) {
            struct EXT2DirectoryEntry entry;
            memcpy(&entry, buffer.buf + offset, sizeof(entry));
            if (entry.inode != 0 &&
                !(logical == 0 && (offset == 0 || offset == 12)))
                *empty = false;
            offset += entry.rec_len;
        }
    }
    return true;
}

static int8_t delete_request(struct EXT2DriverRequest request) {
    if (!ready || !valid_name(request.name, request.name_len, false)) return -1;
    struct EXT2Inode parent;
    if (!valid_directory(request.parent_inode, &parent))
        return io_failed ? -1 : 3;
    struct DirectoryLocation location;
    bool found = false;
    if (!scan_directory(request.parent_inode, &parent, request.name,
                        request.name_len, &location, &found, 0))
        return io_failed ? -1 : 3;
    if (!found) return 1;
    struct EXT2Inode node;
    if (!read_inode(location.entry.inode, &node)) return -1;
    bool is_directory = (node.i_mode & 0xF000u) == EXT2_S_IFDIR;
    if (is_directory != request.is_directory ||
        (is_directory ? location.entry.file_type != EXT2_FT_DIR :
                        location.entry.file_type != EXT2_FT_REG_FILE))
        return 1;
    if (location.entry.inode == ROOT_INODE) return 1;
    if (is_directory) {
        bool empty;
        if (!directory_empty_node(location.entry.inode, &node, &empty)) return -1;
        if (!empty) return 2;
    }
    if (!remove_directory_entry(&location) ||
        !free_inode(location.entry.inode, &node)) {
        ready = false;
        return -1;
    }
    return persist_metadata() ? 0 : -1;
}

int8_t delete(struct EXT2DriverRequest request) {
    return delete_request(request);
}

uint32_t allocate_node(void) {
    if (!ready) return 0;
    uint32_t inode = allocate_inode();
    if (inode == 0 || !persist_metadata()) return 0;
    return inode;
}

void init_directory_table(struct EXT2Inode *node, uint32_t inode,
                          uint32_t parent_inode) {
    if (!ready || node == 0 || inode == 0 || inode > TOTAL_INODES ||
        parent_inode == 0 || parent_inode > TOTAL_INODES ||
        !bit_get(&inode_maps[inode_to_bgd(inode)], inode_to_local(inode)) ||
        !bit_get(&inode_maps[inode_to_bgd(parent_inode)], inode_to_local(parent_inode)) ||
        node->i_blocks != 0)
        return;
    uint32_t block = allocate_block();
    if (block == 0) return;
    memset(node, 0, sizeof(*node));
    node->i_mode = EXT2_S_IFDIR;
    node->i_size = BLOCK_SIZE;
    node->i_blocks = 1;
    node->i_block[0] = block;
    if (!initialize_directory_block(block, inode, parent_inode) ||
        !write_inode(inode, node))
        return;
    ++groups.table[inode_to_bgd(inode)].bg_used_dirs_count;
    (void)persist_metadata();
}

void allocate_node_blocks(void *ptr, struct EXT2Inode *node,
                          uint32_t prefered_bgd) {
    if (!ready || node == 0 || (node->i_size != 0 && ptr == 0)) return;
    uint32_t count = data_blocks_for_size(node->i_size);
    if (count > TOTAL_BLOCKS || count >= TRIPLE_END ||
        total_blocks_for(count) > superblock.s_free_blocks_count)
        return;
    for (uint32_t index = 0; index < 15; ++index)
        if (node->i_block[index] != 0) return;
    uint32_t copied = 0;
    for (uint32_t index = 0; index < count; ++index) {
        uint32_t block = allocate_block_from(prefered_bgd);
        if (block == 0 || !append_data_block(node, index, block)) {
            ready = false;
            return;
        }
        struct BlockBuffer buffer;
        memset(&buffer, 0, sizeof(buffer));
        uint32_t amount = node->i_size - copied;
        if (amount > BLOCK_SIZE) amount = BLOCK_SIZE;
        memcpy(buffer.buf, (const uint8_t *)ptr + copied, amount);
        if (!write_block(block, &buffer)) return;
        copied += amount;
    }
    (void)persist_metadata();
}

void deallocate_node(uint32_t inode) {
    if (!ready || inode == ROOT_INODE) return;
    struct EXT2Inode node;
    if (!read_inode(inode, &node)) return;
    if (free_inode(inode, &node)) (void)persist_metadata();
}

static bool free_locations(const uint32_t *locations, uint32_t blocks,
                           uint32_t depth, uint32_t *last_group) {
    if (depth > 3) return false;
    uint32_t capacity = 1;
    for (uint32_t level = 0; level < depth; ++level)
        capacity *= POINTERS_PER_BLOCK;
    uint32_t count = (blocks + capacity - 1) / capacity;
    if (count > POINTERS_PER_BLOCK) return false;
    uint32_t remaining = blocks;
    for (uint32_t index = 0; index < count; ++index) {
        uint32_t amount = remaining > capacity ? capacity : remaining;
        if (depth == 0) {
            if (!release_block(locations[index])) return false;
        } else if (!free_indirect_tree(locations[index], depth, amount)) {
            return false;
        }
        if (last_group != 0) *last_group = block_group(locations[index]);
        remaining -= amount;
    }
    return true;
}

void deallocate_blocks(void *loc, uint32_t blocks) {
    if (!ready || loc == 0 || blocks == 0 || blocks >= TRIPLE_END) return;
    uint32_t locations[15];
    memcpy(locations, loc, sizeof(locations));
    uint32_t direct = blocks > DIRECT_BLOCKS ? DIRECT_BLOCKS : blocks;
    if (!free_locations(locations, direct, 0, 0)) {
        ready = false;
        return;
    }
    blocks -= direct;
    if (blocks != 0) {
        uint32_t single = blocks > SINGLE_BLOCKS ? SINGLE_BLOCKS : blocks;
        if (!free_indirect_tree(locations[12], 1, single)) {
            ready = false;
            return;
        }
        blocks -= single;
    }
    if (blocks != 0) {
        uint32_t doubly = blocks > DOUBLE_BLOCKS ? DOUBLE_BLOCKS : blocks;
        if (!free_indirect_tree(locations[13], 2, doubly)) {
            ready = false;
            return;
        }
        blocks -= doubly;
    }
    if (blocks != 0 && !free_indirect_tree(locations[14], 3, blocks)) {
        ready = false;
        return;
    }
    (void)persist_metadata();
}

uint32_t deallocate_block(uint32_t *locations, uint32_t blocks,
                          struct BlockBuffer *bitmap, uint32_t depth,
                          uint32_t *last_bgd, bool bgd_loaded) {
    (void)bgd_loaded;
    if (!ready || locations == 0 || blocks == 0 || depth > 3)
        return GROUPS_COUNT;
    uint32_t last = GROUPS_COUNT;
    if (!free_locations(locations, blocks, depth, &last) ||
        last >= GROUPS_COUNT || !persist_metadata()) {
        ready = false;
        return GROUPS_COUNT;
    }
    if (last_bgd != 0) *last_bgd = last;
    if (bitmap != 0) memcpy(bitmap, &block_maps[last], sizeof(*bitmap));
    return last;
}

int8_t ext2_lookup(struct EXT2DriverRequest request, struct EXT2DirectoryItem *item) {
    if (!ready || item == 0 || !valid_name(request.name, request.name_len, true)) return -1;
    struct EXT2Inode parent, node;
    struct DirectoryLocation location;
    bool found = false;
    if (!valid_directory(request.parent_inode, &parent) ||
        !scan_directory(request.parent_inode, &parent, request.name, request.name_len,
                        &location, &found, 0)) return -1;
    if (!found) return 1;
    if (!read_inode(location.entry.inode, &node)) return -1;
    memset(item, 0, sizeof(*item));
    item->inode = location.entry.inode;
    item->size = node.i_size;
    item->file_type = location.entry.file_type;
    item->name_len = request.name_len;
    memcpy(item->name, request.name, request.name_len);
    return 0;
}

int8_t ext2_list(uint32_t parent, uint32_t index, struct EXT2DirectoryItem *item) {
    struct EXT2Inode node;
    if (!ready || item == 0 || !valid_directory(parent, &node) ||
        !scan_directory(parent, &node, 0, 0, 0, 0, 0)) return -1;
    for (uint32_t logical = 0; logical < data_blocks_for_size(node.i_size); ++logical) {
        uint32_t block;
        struct BlockBuffer buffer;
        if (!resolve_data_block(&node, logical, &block) || !read_block(block, &buffer)) return -1;
        for (uint32_t offset = 0; offset < BLOCK_SIZE;) {
            struct EXT2DirectoryEntry entry;
            memcpy(&entry, buffer.buf + offset, sizeof(entry));
            if (entry.inode && !(logical == 0 && (offset == 0 || offset == 12))) {
                if (index-- == 0) {
                    struct EXT2Inode child;
                    if (!read_inode(entry.inode, &child)) return -1;
                    memset(item, 0, sizeof(*item));
                    item->inode = entry.inode;
                    item->size = child.i_size;
                    item->file_type = entry.file_type;
                    item->name_len = (uint8_t)entry.name_len;
                    memcpy(item->name, buffer.buf + offset + sizeof(entry), entry.name_len);
                    return 0;
                }
            }
            offset += entry.rec_len;
        }
    }
    return 1;
}

/*
 * Moves or renames an EXT2 file or directory by relinking directory records
 * without copying data blocks. Guards against destination name collisions and
 * directory subtree cycles, inserts the new record, removes the old one, and
 * updates `..` when moving a directory across parents.
 */
int8_t ext2_move(struct EXT2DriverRequest source, uint32_t destination_parent,
                 const char *name, uint8_t name_len) {
    if (!ready || !valid_name(source.name, source.name_len, false) ||
        !valid_name(name, name_len, false)) return -1;
    struct EXT2Inode parent, destination, node;
    struct DirectoryLocation location;
    bool found = false;
    if (!valid_directory(source.parent_inode, &parent) ||
        !valid_directory(destination_parent, &destination) ||
        !scan_directory(source.parent_inode, &parent, source.name, source.name_len,
                        &location, &found, 0)) return -1;
    if (!found) return 1;
    uint32_t inode = location.entry.inode;
    if (inode == ROOT_INODE || !read_inode(inode, &node)) return -1;
    if (source.parent_inode == destination_parent &&
        same_name(source.name, source.name_len, name, name_len)) return 0;
    struct DirectorySlot slot = {0};
    if (!scan_directory(destination_parent, &destination, name, name_len, 0, &found, &slot)) return -1;
    if (found) return 2;
    if ((node.i_mode & 0xF000u) == EXT2_S_IFDIR) {
        uint32_t ancestor = destination_parent;
        for (uint32_t depth = 0;; ++depth) {
            if (ancestor == inode || depth >= TOTAL_INODES) return -1;
            if (ancestor == ROOT_INODE) break;
            struct EXT2DirectoryItem info;
            struct EXT2DriverRequest up = {.name = "..", .name_len = 2, .parent_inode = ancestor};
            if (ext2_lookup(up, &info) != 0 || info.file_type != EXT2_FT_DIR) return -1;
            ancestor = info.inode;
        }
    }
    if (source.parent_inode == destination_parent && get_entry_record_len(name_len) <= location.entry.rec_len) {
        struct BlockBuffer buffer;
        if (!read_block(location.block, &buffer)) return -1;
        set_entry(buffer.buf, location.offset, inode, location.entry.rec_len, name, name_len,
                  location.entry.file_type);
        return write_block(location.block, &buffer) ? 0 : -1;
    }
    if (!slot.found) {
        uint32_t blocks = data_blocks_for_size(destination.i_size);
        if (total_blocks_for(blocks + 1) - total_blocks_for(blocks) > superblock.s_free_blocks_count) return -1;
    }
    if (!insert_directory_entry(&destination, destination_parent, &slot, inode, name,
                                 name_len, location.entry.file_type)) { ready = false; return -1; }
    /* Insertion may split a source record's slack: locate it again before removal. */
    if (!valid_directory(source.parent_inode, &parent) ||
        !scan_directory(source.parent_inode, &parent, source.name, source.name_len,
                        &location, &found, 0) || !found || !remove_directory_entry(&location)) {
        ready = false;
        return -1;
    }
    if ((node.i_mode & 0xF000u) == EXT2_S_IFDIR && source.parent_inode != destination_parent) {
        struct BlockBuffer buffer;
        if (!read_block(node.i_block[0], &buffer)) return -1;
        struct EXT2DirectoryEntry dotdot;
        memcpy(&dotdot, buffer.buf + 12, sizeof(dotdot));
        dotdot.inode = destination_parent;
        memcpy(buffer.buf + 12, &dotdot, sizeof(dotdot));
        if (!write_block(node.i_block[0], &buffer)) return -1;
    }
    return persist_metadata() ? 0 : -1;
}
