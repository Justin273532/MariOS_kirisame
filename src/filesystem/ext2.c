#include <stdint.h>
#include <stdbool.h>
#include "header/stdlib/string.h"
#include "header/filesystem/ext2.h"

/* IF2130's deliberately small format is not the Linux ext2 disk format.
 * Inodes occupy seven 70-byte records per sector; the remaining 22 bytes are
 * padding. All bitmap indexes are local to their group, least-significant-bit
 * first. i_blocks includes indirect pointer sectors. Mutations retain sector
 * before-images in RAM for rollback on I/O failure. This is not a persistent
 * journal: power loss during a mutation still requires offline inspection.
 */
#define TOTAL_BLOCKS (DISK_SPACE / BLOCK_SIZE)
#define TOTAL_INODES (INODES_PER_GROUP * GROUPS_COUNT)
#define POINTERS_PER_BLOCK (BLOCK_SIZE / sizeof(uint32_t))
#define DIRECT_BLOCKS 12u
#define SINGLE_END (DIRECT_BLOCKS + POINTERS_PER_BLOCK)
#define MAX_DATA_BLOCKS (SINGLE_END + POINTERS_PER_BLOCK * POINTERS_PER_BLOCK)
#define ROOT_INODE 1u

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

/* Bounded by the fixed 4 MiB volume, kept in BSS rather than the 2 MiB stack.
 * Capture even free data sectors so a rejected operation restores exact bytes.
 * Record the attempted sector before writing: a failed write may be partial.
 * The driver is synchronous and is not called by interrupt handlers. */
static struct BlockBuffer undo_data[TOTAL_BLOCKS];
static uint32_t undo_order[TOTAL_BLOCKS];
static bool undo_saved[TOTAL_BLOCKS];
static uint32_t undo_count;
static bool transaction_active, rollback_pending;

static void transaction_begin(void) {
    memset(undo_saved, 0, sizeof(undo_saved));
    undo_count = 0;
    transaction_active = true;
}

static bool rollback(void) {
    bool restored = true;
    transaction_active = false;
    for (uint32_t index = undo_count; index != 0; --index) {
        uint32_t block = undo_order[index - 1];
        write_blocks(&undo_data[block], block, 1);
        if (disk_has_error()) restored = false;
    }
    rollback_pending = !restored;
    if (restored) undo_count = 0;
    return restored;
}

static void transaction_finish(bool success) {
    transaction_active = false;
    if (success) {
        undo_count = 0;
    } else if (undo_count != 0) {
        ready = false; /* Cached allocation state must be reloaded. */
        (void)rollback();
    }
}

/* Scratch for mount-time consistency checks; never placed on the kernel stack. */
static uint8_t owned_blocks[TOTAL_BLOCKS];
static uint16_t inode_references[TOTAL_INODES];
static uint32_t discovered_parent[TOTAL_INODES];
static uint32_t directory_parent[TOTAL_INODES];
struct MountName {
    uint32_t hash;
    uint32_t block;
    uint16_t offset;
    uint16_t length;
};
static struct MountName mount_names[TOTAL_INODES];

struct DirectoryLocation {
    uint32_t block;
    uint16_t offset;
    uint16_t previous;
    struct EXT2DirectoryEntry entry;
};

struct DirectorySlot {
    bool available;
    bool split;
    uint32_t block;
    uint16_t offset;
};

_Static_assert(sizeof(struct EXT2Superblock) == 44, "kit superblock layout");
_Static_assert(sizeof(struct EXT2BlockGroupDescriptor) == 32, "kit group layout");
_Static_assert(sizeof(struct EXT2Inode) == 70, "kit inode layout");
_Static_assert(sizeof(struct EXT2DirectoryEntry) == 9, "kit directory layout");
#if UINTPTR_MAX == UINT32_MAX
_Static_assert(sizeof(struct EXT2DriverRequest) == 18, "32-bit kit request layout");
_Static_assert(__builtin_offsetof(struct EXT2DriverRequest, parent_inode) == 9, "kit parent offset");
_Static_assert(__builtin_offsetof(struct EXT2DriverRequest, buffer_size) == 13, "kit buffer-size offset");
_Static_assert(__builtin_offsetof(struct EXT2DriverRequest, is_directory) == 17, "kit selector offset");
#endif
_Static_assert(INODES_PER_TABLE == 7, "seven padded inodes per sector");
_Static_assert(GROUPS_COUNT == 8, "eight block groups");
_Static_assert(BLOCKS_PER_GROUP == 1024, "1024 sectors per group");
_Static_assert(TOTAL_INODES == 896, "896 inode records");
_Static_assert(GROUPS_COUNT * BLOCKS_PER_GROUP == TOTAL_BLOCKS, "geometry covers the disk");

static bool disk_read(uint32_t block, void *buffer) {
    if (block >= TOTAL_BLOCKS || io_failed) return false;
    read_blocks(buffer, block, 1);
    if (disk_has_error()) { io_failed = true; ready = false; return false; }
    return true;
}

static bool disk_write(uint32_t block, const void *buffer) {
    if (block >= TOTAL_BLOCKS || io_failed) return false;
    if (transaction_active && !undo_saved[block]) {
        if (!disk_read(block, &undo_data[block])) return false;
        undo_saved[block] = true;
        undo_order[undo_count++] = block;
    }
    write_blocks(buffer, block, 1);
    if (disk_has_error()) { io_failed = true; ready = false; return false; }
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

static uint32_t metadata_blocks(uint32_t group) { return group == 0 ? 21u : 18u; }

uint32_t inode_to_bgd(uint32_t inode) {
    return inode > 0 && inode <= TOTAL_INODES ? (inode - 1) / INODES_PER_GROUP : GROUPS_COUNT;
}

uint32_t inode_to_local(uint32_t inode) {
    return inode > 0 && inode <= TOTAL_INODES ? (inode - 1) % INODES_PER_GROUP : INODES_PER_GROUP;
}

static bool inode_allocated(uint32_t inode) {
    uint32_t group = inode_to_bgd(inode);
    return group < GROUPS_COUNT && bit_get(&inode_maps[group], inode_to_local(inode));
}

static bool data_block_valid(uint32_t block) {
    if (block >= TOTAL_BLOCKS) return false;
    uint32_t group = block / BLOCKS_PER_GROUP;
    uint32_t local = block % BLOCKS_PER_GROUP;
    return local >= metadata_blocks(group) && bit_get(&block_maps[group], local);
}

static uint32_t data_count(const struct EXT2Inode *node) {
    return node->i_size / BLOCK_SIZE + (node->i_size % BLOCK_SIZE != 0);
}

static uint32_t physical_count(uint32_t data_blocks) {
    uint32_t count = data_blocks;
    if (data_blocks > DIRECT_BLOCKS) ++count;
    if (data_blocks > SINGLE_END)
        count += 1 + (data_blocks - SINGLE_END + POINTERS_PER_BLOCK - 1) / POINTERS_PER_BLOCK;
    return count;
}

static bool node_shape_valid(const struct EXT2Inode *node) {
    if (node->i_mode != EXT2_S_IFDIR && node->i_mode != EXT2_S_IFREG) return false;
    uint32_t count = data_count(node);
    if (count == 0 || count > MAX_DATA_BLOCKS || count > TOTAL_BLOCKS) return false;
    if (node->i_mode == EXT2_S_IFDIR && node->i_size % BLOCK_SIZE != 0) return false;
    return node->i_blocks == physical_count(count) && node->i_block[14] == 0;
}

static bool load_node(uint32_t inode, struct EXT2Inode *node) {
    if (!inode_allocated(inode)) return false;
    uint32_t group = inode_to_bgd(inode), local = inode_to_local(inode);
    struct BlockBuffer buffer;
    if (!disk_read(groups.table[group].bg_inode_table + local / INODES_PER_TABLE, &buffer)) return false;
    memcpy(node, buffer.buf + (local % INODES_PER_TABLE) * INODE_SIZE, INODE_SIZE);
    return node_shape_valid(node);
}

static bool store_node(uint32_t inode, const struct EXT2Inode *node) {
    if (!inode_allocated(inode)) return false;
    uint32_t group = inode_to_bgd(inode), local = inode_to_local(inode);
    uint32_t block = groups.table[group].bg_inode_table + local / INODES_PER_TABLE;
    struct BlockBuffer buffer;
    if (!disk_read(block, &buffer)) return false;
    memcpy(buffer.buf + (local % INODES_PER_TABLE) * INODE_SIZE, node, INODE_SIZE);
    return disk_write(block, &buffer);
}

void sync_node(struct EXT2Inode *node, uint32_t inode) {
    if (ready && node != 0 && node_shape_valid(node)) (void)store_node(inode, node);
}

static bool get_data_block(const struct EXT2Inode *node, uint32_t index, uint32_t *result) {
    if (index >= data_count(node)) return false;
    uint32_t block;
    uint32_t pointers[POINTERS_PER_BLOCK];
    if (index < DIRECT_BLOCKS) block = node->i_block[index];
    else if (index < SINGLE_END) {
        if (!data_block_valid(node->i_block[12]) || !disk_read(node->i_block[12], pointers)) return false;
        block = pointers[index - DIRECT_BLOCKS];
    } else {
        uint32_t relative = index - SINGLE_END;
        if (!data_block_valid(node->i_block[13]) || !disk_read(node->i_block[13], pointers)) return false;
        block = pointers[relative / POINTERS_PER_BLOCK];
        if (!data_block_valid(block) || !disk_read(block, pointers)) return false;
        block = pointers[relative % POINTERS_PER_BLOCK];
    }
    if (!data_block_valid(block)) return false;
    *result = block;
    return true;
}

static bool persist_metadata(void) {
    struct BlockBuffer buffer;
    for (uint32_t group = 0; group < GROUPS_COUNT; ++group) {
        if (!disk_write(groups.table[group].bg_block_bitmap, &block_maps[group]) ||
            !disk_write(groups.table[group].bg_inode_bitmap, &inode_maps[group])) return false;
    }
    memset(&buffer, 0, sizeof(buffer));
    memcpy(buffer.buf, &groups, sizeof(groups));
    if (!disk_write(2, &buffer)) return false;
    memset(&buffer, 0, sizeof(buffer));
    memcpy(buffer.buf, &superblock, sizeof(superblock));
    return disk_write(1, &buffer);
}

static uint32_t reserve_block(void) {
    for (uint32_t group = 0; group < GROUPS_COUNT; ++group) {
        if (groups.table[group].bg_free_blocks_count == 0) continue;
        for (uint32_t local = metadata_blocks(group); local < BLOCKS_PER_GROUP; ++local) {
            if (!bit_get(&block_maps[group], local)) {
                bit_set(&block_maps[group], local, true);
                --groups.table[group].bg_free_blocks_count;
                --superblock.s_free_blocks_count;
                return group * BLOCKS_PER_GROUP + local;
            }
        }
    }
    return 0;
}

static bool release_block(uint32_t block) {
    if (!data_block_valid(block)) return false;
    uint32_t group = block / BLOCKS_PER_GROUP;
    bit_set(&block_maps[group], block % BLOCKS_PER_GROUP, false);
    ++groups.table[group].bg_free_blocks_count;
    ++superblock.s_free_blocks_count;
    return true;
}

static uint32_t reserve_inode(void) {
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

static bool new_zero_block(uint32_t *block) {
    struct BlockBuffer zero;
    *block = reserve_block();
    if (*block == 0) return false;
    memset(&zero, 0, sizeof(zero));
    return disk_write(*block, &zero);
}

/* Sequential appends only. The caller preflights data and pointer allocations. */
static bool append_data_block(struct EXT2Inode *node, uint32_t index, uint32_t block) {
    uint32_t pointers[POINTERS_PER_BLOCK];
    if (index < DIRECT_BLOCKS) node->i_block[index] = block;
    else if (index < SINGLE_END) {
        if (index == DIRECT_BLOCKS) {
            uint32_t indirect;
            if (!new_zero_block(&indirect)) return false;
            node->i_block[12] = indirect;
        }
        if (!disk_read(node->i_block[12], pointers)) return false;
        pointers[index - DIRECT_BLOCKS] = block;
        if (!disk_write(node->i_block[12], pointers)) return false;
    } else {
        uint32_t relative = index - SINGLE_END, second_level;
        if (index == SINGLE_END) {
            uint32_t indirect;
            if (!new_zero_block(&indirect)) return false;
            node->i_block[13] = indirect;
        }
        if (!disk_read(node->i_block[13], pointers)) return false;
        if (relative % POINTERS_PER_BLOCK == 0) {
            if (!new_zero_block(&second_level)) return false;
            pointers[relative / POINTERS_PER_BLOCK] = second_level;
            if (!disk_write(node->i_block[13], pointers)) return false;
        } else second_level = pointers[relative / POINTERS_PER_BLOCK];
        if (!disk_read(second_level, pointers)) return false;
        pointers[relative % POINTERS_PER_BLOCK] = block;
        if (!disk_write(second_level, pointers)) return false;
    }
    node->i_blocks = physical_count(index + 1);
    return true;
}

char *get_entry_name(void *entry) { return (char *)entry + sizeof(struct EXT2DirectoryEntry); }
struct EXT2DirectoryEntry *get_directory_entry(void *ptr, uint32_t offset) {
    return (struct EXT2DirectoryEntry *)((uint8_t *)ptr + offset);
}
struct EXT2DirectoryEntry *get_next_directory_entry(struct EXT2DirectoryEntry *entry) {
    return get_directory_entry(entry, entry->rec_len);
}
uint16_t get_entry_record_len(uint8_t name_len) {
    return (uint16_t)((sizeof(struct EXT2DirectoryEntry) + name_len + 3u) & ~3u);
}
uint32_t get_dir_first_child_offset(void *ptr) {
    if (ptr == 0) return 0;
    struct EXT2DirectoryEntry *first = ptr;
    if (first->rec_len < 12 || first->rec_len > BLOCK_SIZE - 12) return 0;
    struct EXT2DirectoryEntry *second = get_next_directory_entry(first);
    if (second->rec_len < 12 || second->rec_len > BLOCK_SIZE - first->rec_len) return 0;
    return first->rec_len + second->rec_len;
}

static bool name_valid(const char *name, uint32_t length, bool allow_reserved) {
    if (name == 0 || length == 0 || length > 255) return false;
    for (uint32_t index = 0; index < length; ++index)
        if (name[index] == '\0' || name[index] == '/') return false;
    if (!allow_reserved && name[0] == '.' && (length == 1 || (length == 2 && name[1] == '.'))) return false;
    return true;
}

static bool name_is(const char *name, uint32_t length, const char *value, uint32_t value_length) {
    return length == value_length && memcmp(name, value, length) == 0;
}

static void write_entry(uint8_t *buffer, uint32_t offset, uint32_t inode, uint16_t rec_len,
                        const char *name, uint8_t name_len, uint8_t type) {
    struct EXT2DirectoryEntry entry;
    memset(buffer + offset, 0, rec_len);
    entry.inode = inode;
    entry.rec_len = rec_len;
    entry.name_len = name_len;
    entry.file_type = type;
    memcpy(buffer + offset, &entry, sizeof(entry));
    if (name_len != 0) memcpy(buffer + offset + sizeof(entry), name, name_len);
}

static bool make_directory_data(uint32_t block, uint32_t inode, uint32_t parent) {
    struct BlockBuffer buffer;
    memset(&buffer, 0, sizeof(buffer));
    write_entry(buffer.buf, 0, inode, 12, ".", 1, EXT2_FT_DIR);
    write_entry(buffer.buf, 12, parent, 12, "..", 2, EXT2_FT_DIR);
    write_entry(buffer.buf, 24, 0, BLOCK_SIZE - 24, 0, 0, EXT2_FT_UNKNOWN);
    return disk_write(block, &buffer);
}

/* Validate the whole parent before returning a match or insertion location.
 * Empty records can occur anywhere after deletion; no inode-zero early exit.
 */
static bool scan_directory(uint32_t inode, const struct EXT2Inode *node,
                           const char *name, uint8_t name_len,
                           struct DirectoryLocation *match, bool *found,
                           struct DirectorySlot *slot, bool mount_check) {
    if (!node_shape_valid(node) || node->i_mode != EXT2_S_IFDIR) return false;
    bool dot_seen = false, parent_seen = false;
    uint32_t names_seen = 0;
    uint16_t needed = get_entry_record_len(name_len);
    if (found != 0) *found = false;
    if (slot != 0) slot->available = false;
    for (uint32_t logical = 0; logical < data_count(node); ++logical) {
        uint32_t block;
        struct BlockBuffer buffer;
        if (!get_data_block(node, logical, &block) || !disk_read(block, &buffer)) return false;
        uint32_t offset = 0;
        uint16_t previous = BLOCK_SIZE;
        while (offset < BLOCK_SIZE) {
            struct EXT2DirectoryEntry entry;
            if (BLOCK_SIZE - offset < sizeof(entry)) return false;
            memcpy(&entry, buffer.buf + offset, sizeof(entry));
            if (entry.rec_len < 12 || entry.rec_len % 4 != 0 || entry.rec_len > BLOCK_SIZE - offset) return false;
            const char *entry_name = (const char *)(buffer.buf + offset + sizeof(entry));
            if (entry.inode == 0) {
                if (entry.name_len != 0 || entry.file_type != EXT2_FT_UNKNOWN) return false;
                if (slot != 0 && !slot->available && entry.rec_len >= needed) {
                    slot->available = true; slot->split = false; slot->block = block; slot->offset = (uint16_t)offset;
                }
            } else {
                if (entry.name_len > 255 || get_entry_record_len((uint8_t)entry.name_len) > entry.rec_len ||
                    !name_valid(entry_name, entry.name_len, true) || !inode_allocated(entry.inode) ||
                    (entry.file_type != EXT2_FT_DIR && entry.file_type != EXT2_FT_REG_FILE)) return false;
                bool dot = name_is(entry_name, entry.name_len, ".", 1);
                bool dotdot = name_is(entry_name, entry.name_len, "..", 2);
                if (dot) {
                    if (dot_seen || logical != 0 || offset != 0 || entry.inode != inode || entry.file_type != EXT2_FT_DIR || entry.rec_len != 12) return false;
                    dot_seen = true;
                } else if (dotdot) {
                    if (parent_seen || logical != 0 || offset != 12 || entry.rec_len != 12 || entry.file_type != EXT2_FT_DIR ||
                        (inode == ROOT_INODE && entry.inode != ROOT_INODE)) return false;
                    parent_seen = true;
                    if (mount_check) directory_parent[inode - 1] = entry.inode;
                }
                if (mount_check) {
                    struct EXT2Inode child;
                    if (!load_node(entry.inode, &child) ||
                        (entry.file_type == EXT2_FT_DIR) != (child.i_mode == EXT2_S_IFDIR)) return false;
                    if (!dot && !dotdot) {
                        uint32_t hash = 2166136261u;
                        for (uint32_t index = 0; index < entry.name_len; ++index)
                            hash = (hash ^ (uint8_t)entry_name[index]) * 16777619u;
                        for (uint32_t index = 0; index < names_seen; ++index) {
                            if (mount_names[index].hash == hash && mount_names[index].length == entry.name_len) {
                                struct BlockBuffer earlier;
                                if (!disk_read(mount_names[index].block, &earlier)) return false;
                                if (memcmp(earlier.buf + mount_names[index].offset + sizeof(entry), entry_name, entry.name_len) == 0) return false;
                            }
                        }
                        if (names_seen >= TOTAL_INODES) return false;
                        mount_names[names_seen].hash = hash;
                        mount_names[names_seen].block = block;
                        mount_names[names_seen].offset = (uint16_t)offset;
                        mount_names[names_seen++].length = entry.name_len;
                        if (entry.inode == ROOT_INODE || ++inode_references[entry.inode - 1] != 1) return false;
                        discovered_parent[entry.inode - 1] = inode;
                    }
                }
                if (name != 0 && name_is(entry_name, entry.name_len, name, name_len)) {
                    if (found == 0 || *found) return false;
                    *found = true;
                    if (match != 0) {
                        match->block = block; match->offset = (uint16_t)offset;
                        match->previous = previous; match->entry = entry;
                    }
                }
                uint16_t used = get_entry_record_len((uint8_t)entry.name_len);
                if (slot != 0 && !slot->available && entry.rec_len - used >= needed) {
                    slot->available = true; slot->split = true; slot->block = block; slot->offset = (uint16_t)offset;
                }
            }
            previous = (uint16_t)offset;
            offset += entry.rec_len;
        }
    }
    return dot_seen && parent_seen;
}

static bool insert_entry(struct EXT2Inode *parent, uint32_t parent_inode,
                          struct DirectorySlot *slot, uint32_t inode,
                          const char *name, uint8_t name_len, uint8_t type) {
    struct BlockBuffer buffer;
    if (!slot->available) {
        uint32_t index = data_count(parent), block = reserve_block();
        if (block == 0 || !append_data_block(parent, index, block)) return false;
        parent->i_size += BLOCK_SIZE;
        memset(&buffer, 0, sizeof(buffer));
        write_entry(buffer.buf, 0, inode, BLOCK_SIZE, name, name_len, type);
        if (!disk_write(block, &buffer)) return false;
        return store_node(parent_inode, parent);
    }
    if (!disk_read(slot->block, &buffer)) return false;
    struct EXT2DirectoryEntry current;
    memcpy(&current, buffer.buf + slot->offset, sizeof(current));
    uint32_t offset = slot->offset;
    uint16_t available = current.rec_len;
    if (slot->split) {
        uint16_t used = get_entry_record_len((uint8_t)current.name_len);
        current.rec_len = used;
        memcpy(buffer.buf + offset, &current, sizeof(current));
        offset += used;
        available -= used;
    }
    write_entry(buffer.buf, offset, inode, available, name, name_len, type);
    return disk_write(slot->block, &buffer);
}

static bool remove_entry(const struct DirectoryLocation *location) {
    struct BlockBuffer buffer;
    if (!disk_read(location->block, &buffer)) return false;
    if (location->previous != BLOCK_SIZE) {
        struct EXT2DirectoryEntry previous;
        memcpy(&previous, buffer.buf + location->previous, sizeof(previous));
        const char *previous_name = (const char *)(buffer.buf + location->previous + sizeof(previous));
        bool reserved = name_is(previous_name, previous.name_len, ".", 1) ||
                        name_is(previous_name, previous.name_len, "..", 2);
        if (reserved) {
            write_entry(buffer.buf, location->offset, 0, location->entry.rec_len, 0, 0, EXT2_FT_UNKNOWN);
        } else {
            previous.rec_len += location->entry.rec_len;
            memcpy(buffer.buf + location->previous, &previous, sizeof(previous));
            memset(buffer.buf + location->offset, 0, location->entry.rec_len);
        }
    } else write_entry(buffer.buf, location->offset, 0, location->entry.rec_len, 0, 0, EXT2_FT_UNKNOWN);
    return disk_write(location->block, &buffer);
}

static bool mark_owned(uint32_t block) {
    if (!data_block_valid(block) || owned_blocks[block] != 0) return false;
    owned_blocks[block] = 1;
    return true;
}

/* Checks complete pointer trees, including zeroed unused entries. */
static bool validate_node_blocks(const struct EXT2Inode *node, bool mark) {
    if (!node_shape_valid(node)) return false;
    /* Mount calls accumulate ownership across all nodes; ordinary operations
     * reset this scratch map and still reject aliases inside a single inode. */
    if (!mark) memset(owned_blocks, 0, sizeof(owned_blocks));
    uint32_t count = data_count(node);
    for (uint32_t index = 0; index < DIRECT_BLOCKS; ++index) {
        if (index < count) {
            if (!data_block_valid(node->i_block[index]) || !mark_owned(node->i_block[index])) return false;
        } else if (node->i_block[index] != 0) return false;
    }
    uint32_t pointers[POINTERS_PER_BLOCK];
    if (count > DIRECT_BLOCKS) {
        if (!data_block_valid(node->i_block[12]) || !mark_owned(node->i_block[12]) ||
            !disk_read(node->i_block[12], pointers)) return false;
        uint32_t used = count - DIRECT_BLOCKS;
        if (used > POINTERS_PER_BLOCK) used = POINTERS_PER_BLOCK;
        for (uint32_t index = 0; index < POINTERS_PER_BLOCK; ++index) {
            if (index < used) {
                if (!data_block_valid(pointers[index]) || !mark_owned(pointers[index])) return false;
            } else if (pointers[index] != 0) return false;
        }
    } else if (node->i_block[12] != 0) return false;
    if (count > SINGLE_END) {
        if (!data_block_valid(node->i_block[13]) || !mark_owned(node->i_block[13]) ||
            !disk_read(node->i_block[13], pointers)) return false;
        uint32_t left = count - SINGLE_END;
        uint32_t second[POINTERS_PER_BLOCK];
        for (uint32_t outer = 0; outer < POINTERS_PER_BLOCK; ++outer) {
            if (left != 0) {
                if (!data_block_valid(pointers[outer]) || !mark_owned(pointers[outer]) ||
                    !disk_read(pointers[outer], second)) return false;
                uint32_t used = left > POINTERS_PER_BLOCK ? POINTERS_PER_BLOCK : left;
                for (uint32_t inner = 0; inner < POINTERS_PER_BLOCK; ++inner) {
                    if (inner < used) {
                        if (!data_block_valid(second[inner]) || !mark_owned(second[inner])) return false;
                    } else if (second[inner] != 0) return false;
                }
                left -= used;
            } else if (pointers[outer] != 0) return false;
        }
    } else if (node->i_block[13] != 0) return false;
    return true;
}

static bool validate_metadata(void) {
    if (superblock.s_magic != EXT2_SUPER_MAGIC || superblock.s_inodes_count != TOTAL_INODES ||
        superblock.s_blocks_count != TOTAL_BLOCKS || superblock.s_r_blocks_count != 0 ||
        superblock.s_first_data_block != 1 || superblock.s_first_ino != ROOT_INODE ||
        superblock.s_blocks_per_group != BLOCKS_PER_GROUP || superblock.s_frags_per_group != BLOCKS_PER_GROUP ||
        superblock.s_inodes_per_group != INODES_PER_GROUP) return false;
    uint32_t free_blocks = 0, free_inodes = 0;
    memset(owned_blocks, 0, sizeof(owned_blocks));
    memset(inode_references, 0, sizeof(inode_references));
    memset(discovered_parent, 0, sizeof(discovered_parent));
    memset(directory_parent, 0, sizeof(directory_parent));
    for (uint32_t group = 0; group < GROUPS_COUNT; ++group) {
        uint32_t base = group * BLOCKS_PER_GROUP;
        uint32_t map = base + (group == 0 ? 3u : 0u);
        if (groups.table[group].bg_block_bitmap != map || groups.table[group].bg_inode_bitmap != map + 1 ||
            groups.table[group].bg_inode_table != map + 2) return false;
        if (!disk_read(map, &block_maps[group]) || !disk_read(map + 1, &inode_maps[group])) return false;
        uint32_t blocks = 0, inodes = 0;
        for (uint32_t local = 0; local < BLOCKS_PER_GROUP; ++local) {
            bool used = bit_get(&block_maps[group], local);
            if (local < metadata_blocks(group)) {
                if (!used) return false;
                owned_blocks[base + local] = 1;
            }
            if (!used) ++blocks;
        }
        for (uint32_t local = 0; local < INODES_PER_GROUP; ++local)
            if (!bit_get(&inode_maps[group], local)) ++inodes;
        if (blocks != groups.table[group].bg_free_blocks_count || inodes != groups.table[group].bg_free_inodes_count) return false;
        free_blocks += blocks; free_inodes += inodes;
    }
    if (free_blocks != superblock.s_free_blocks_count || free_inodes != superblock.s_free_inodes_count ||
        !inode_allocated(ROOT_INODE)) return false;
    uint32_t directories[GROUPS_COUNT];
    memset(directories, 0, sizeof(directories));
    for (uint32_t inode = 1; inode <= TOTAL_INODES; ++inode) {
        if (!inode_allocated(inode)) continue;
        struct EXT2Inode node;
        if (!load_node(inode, &node) || !validate_node_blocks(&node, true)) return false;
        if (inode == ROOT_INODE && node.i_mode != EXT2_S_IFDIR) return false;
        if (node.i_mode == EXT2_S_IFDIR) {
            ++directories[inode_to_bgd(inode)];
            if (!scan_directory(inode, &node, 0, 0, 0, 0, 0, true)) return false;
        }
    }
    for (uint32_t group = 0; group < GROUPS_COUNT; ++group) {
        if (directories[group] != groups.table[group].bg_used_dirs_count) return false;
        for (uint32_t local = 0; local < BLOCKS_PER_GROUP; ++local)
            if (bit_get(&block_maps[group], local) != (owned_blocks[group * BLOCKS_PER_GROUP + local] != 0)) return false;
    }
    for (uint32_t inode = 1; inode <= TOTAL_INODES; ++inode) {
        if (!inode_allocated(inode)) continue;
        if (inode != ROOT_INODE && inode_references[inode - 1] != 1) return false;
        if (directory_parent[inode - 1] != 0) {
            if (inode == ROOT_INODE) {
                if (directory_parent[0] != ROOT_INODE) return false;
            } else if (directory_parent[inode - 1] != discovered_parent[inode - 1]) return false;
            uint32_t cursor = inode, steps = 0;
            while (cursor != ROOT_INODE) {
                if (++steps > TOTAL_INODES || cursor == 0 || cursor > TOTAL_INODES) return false;
                cursor = directory_parent[cursor - 1];
            }
        }
    }
    return true;
}

bool filesystem_ext2_is_ready(void) { return ready; }

bool is_empty_storage(void) {
    struct BlockBuffer buffer;
    if (!disk_read(BOOT_SECTOR, &buffer)) return false;
    return memcmp(buffer.buf, fs_signature, BLOCK_SIZE) != 0;
}

static bool storage_all_zero(void) {
    struct BlockBuffer buffer;
    for (uint32_t block = 0; block < TOTAL_BLOCKS; ++block) {
        if (!disk_read(block, &buffer)) return false;
        for (uint32_t index = 0; index < BLOCK_SIZE; ++index)
            if (buffer.buf[index] != 0) return false;
    }
    return true;
}

void create_ext2(void) {
    ready = false;
    if (rollback_pending && !rollback()) return;
    io_failed = false;
    /* Explicit formatter still refuses all existing nonzero images. */
    if (!storage_all_zero()) return;
    transaction_begin();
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
        uint32_t map = group * BLOCKS_PER_GROUP + (group == 0 ? 3u : 0u);
        groups.table[group].bg_block_bitmap = map;
        groups.table[group].bg_inode_bitmap = map + 1;
        groups.table[group].bg_inode_table = map + 2;
        groups.table[group].bg_free_blocks_count = BLOCKS_PER_GROUP - metadata_blocks(group);
        groups.table[group].bg_free_inodes_count = INODES_PER_GROUP;
        superblock.s_free_blocks_count += groups.table[group].bg_free_blocks_count;
        superblock.s_free_inodes_count += INODES_PER_GROUP;
        for (uint32_t local = 0; local < metadata_blocks(group); ++local) bit_set(&block_maps[group], local, true);
    }
    struct EXT2Inode root;
    memset(&root, 0, sizeof(root));
    uint32_t inode = reserve_inode(), block = reserve_block();
    if (inode != ROOT_INODE || block == 0) goto finished;
    root.i_mode = EXT2_S_IFDIR; root.i_size = BLOCK_SIZE; root.i_blocks = 1; root.i_block[0] = block;
    groups.table[0].bg_used_dirs_count = 1;
    if (!make_directory_data(block, inode, inode) || !store_node(inode, &root) || !persist_metadata()) goto finished;
    /* Signature last: an interrupted format is never advertised as complete. */
    if (!disk_write(BOOT_SECTOR, fs_signature)) goto finished;
    ready = validate_metadata();
finished:
    transaction_finish(ready);
}

void initialize_filesystem_ext2(void) {
    struct BlockBuffer buffer;
    ready = false;
    if (rollback_pending && !rollback()) return;
    io_failed = false;
    if (!disk_read(BOOT_SECTOR, &buffer)) return;
    if (memcmp(buffer.buf, fs_signature, BLOCK_SIZE) != 0) { create_ext2(); return; }
    if (!disk_read(1, &buffer)) return;
    memcpy(&superblock, buffer.buf, sizeof(superblock));
    if (!disk_read(2, &buffer)) return;
    memcpy(&groups, buffer.buf, sizeof(groups));
    ready = validate_metadata();
}

static bool valid_parent(uint32_t inode, struct EXT2Inode *parent) {
    return load_node(inode, parent) && parent->i_mode == EXT2_S_IFDIR && validate_node_blocks(parent, false);
}

int8_t read(struct EXT2DriverRequest request) {
    if (!ready || !name_valid(request.name, request.name_len, true)) return -1;
    struct EXT2Inode parent, node;
    struct DirectoryLocation location;
    bool found;
    if (!valid_parent(request.parent_inode, &parent) ||
        !scan_directory(request.parent_inode, &parent, request.name, request.name_len, &location, &found, 0, false)) return 4;
    if (!found) return 3;
    if (!load_node(location.entry.inode, &node)) return -1;
    if (node.i_mode != EXT2_S_IFREG || location.entry.file_type != EXT2_FT_REG_FILE) return 1;
    if (request.buffer_size < node.i_size) return 2;
    if (request.buf == 0 || !validate_node_blocks(&node, false)) return -1;
    uint32_t copied = 0;
    for (uint32_t index = 0; index < data_count(&node); ++index) {
        uint32_t block;
        struct BlockBuffer buffer;
        if (!get_data_block(&node, index, &block) || !disk_read(block, &buffer)) return -1;
        uint32_t amount = node.i_size - copied;
        if (amount > BLOCK_SIZE) amount = BLOCK_SIZE;
        memcpy((uint8_t *)request.buf + copied, buffer.buf, amount);
        copied += amount;
    }
    return 0;
}

int8_t read_directory(struct EXT2DriverRequest *request) {
    if (!ready || request == 0 || !name_valid(request->name, request->name_len, true)) return -1;
    struct EXT2Inode parent, node;
    struct DirectoryLocation location;
    bool found;
    if (!valid_parent(request->parent_inode, &parent) ||
        !scan_directory(request->parent_inode, &parent, request->name, request->name_len, &location, &found, 0, false)) return 3;
    if (!found) return 2;
    if (!load_node(location.entry.inode, &node)) return -1;
    if (node.i_mode != EXT2_S_IFDIR || location.entry.file_type != EXT2_FT_DIR) return 1;
    if (request->buf == 0 || request->buffer_size < INODE_SIZE || !validate_node_blocks(&node, false) ||
        !scan_directory(location.entry.inode, &node, 0, 0, 0, 0, 0, false)) return -1;
    memcpy(request->buf, &node, INODE_SIZE);
    return 0;
}

static int8_t write_request(struct EXT2DriverRequest *request) {
    if (!ready || request == 0 || !name_valid(request->name, request->name_len, false)) return -1;
    struct EXT2Inode parent;
    struct DirectorySlot slot;
    bool found;
    if (!valid_parent(request->parent_inode, &parent) ||
        !scan_directory(request->parent_inode, &parent, request->name, request->name_len, 0, &found, &slot, false)) return 2;
    if (found) return 1;
    bool directory = request->buffer_size == 0;
    if (!directory && request->buf == 0) return -1;
    uint32_t size = directory ? BLOCK_SIZE : request->buffer_size;
    uint32_t count = size / BLOCK_SIZE + (size % BLOCK_SIZE != 0);
    if (count > MAX_DATA_BLOCKS || count > TOTAL_BLOCKS) return -1;
    uint32_t needed = physical_count(count);
    if (!slot.available) {
        uint32_t parent_count = data_count(&parent);
        if (parent_count >= MAX_DATA_BLOCKS) return -1;
        needed += physical_count(parent_count + 1) - physical_count(parent_count);
    }
    /* Every resource check precedes the first disk write or bitmap mutation. */
    if (superblock.s_free_inodes_count == 0 || needed > superblock.s_free_blocks_count) return -1;
    uint32_t inode = reserve_inode();
    if (inode == 0) return -1;
    struct EXT2Inode node;
    memset(&node, 0, sizeof(node));
    node.i_mode = directory ? EXT2_S_IFDIR : EXT2_S_IFREG;
    node.i_size = size;
    uint32_t copied = 0;
    for (uint32_t index = 0; index < count; ++index) {
        uint32_t block = reserve_block();
        if (block == 0 || !append_data_block(&node, index, block)) { ready = false; return -1; }
        if (directory) {
            if (!make_directory_data(block, inode, request->parent_inode)) return -1;
        } else {
            struct BlockBuffer buffer;
            uint32_t amount = size - copied;
            if (amount > BLOCK_SIZE) amount = BLOCK_SIZE;
            memset(&buffer, 0, sizeof(buffer));
            memcpy(buffer.buf, (const uint8_t *)request->buf + copied, amount);
            if (!disk_write(block, &buffer)) return -1;
            copied += amount;
        }
    }
    if (!store_node(inode, &node) ||
        !insert_entry(&parent, request->parent_inode, &slot, inode, request->name, request->name_len,
                      directory ? EXT2_FT_DIR : EXT2_FT_REG_FILE)) { ready = false; return -1; }
    if (directory) ++groups.table[inode_to_bgd(inode)].bg_used_dirs_count;
    return persist_metadata() ? 0 : -1;
}

int8_t write(struct EXT2DriverRequest *request) {
    if (!ready) return -1;
    transaction_begin();
    int8_t result = write_request(request);
    transaction_finish(result == 0);
    return result;
}

static bool directory_empty_checked(uint32_t inode, const struct EXT2Inode *node, bool *empty) {
    if (!scan_directory(inode, node, 0, 0, 0, 0, 0, false)) return false;
    *empty = true;
    for (uint32_t index = 0; index < data_count(node); ++index) {
        uint32_t block;
        struct BlockBuffer buffer;
        if (!get_data_block(node, index, &block) || !disk_read(block, &buffer)) return false;
        uint32_t offset = 0;
        while (offset < BLOCK_SIZE) {
            struct EXT2DirectoryEntry entry;
            memcpy(&entry, buffer.buf + offset, sizeof(entry));
            if (entry.inode != 0 && !(index == 0 && (offset == 0 || offset == 12))) *empty = false;
            offset += entry.rec_len;
        }
    }
    return true;
}

bool is_directory_empty(uint32_t inode) {
    struct EXT2Inode node;
    bool empty = false;
    return ready && valid_parent(inode, &node) && directory_empty_checked(inode, &node, &empty) && empty;
}

static bool free_node_blocks(const struct EXT2Inode *node) {
    uint32_t count = data_count(node);
    for (uint32_t index = 0; index < count; ++index) {
        uint32_t block;
        if (!get_data_block(node, index, &block) || !release_block(block)) return false;
    }
    if (count > DIRECT_BLOCKS && !release_block(node->i_block[12])) return false;
    if (count > SINGLE_END) {
        uint32_t pointers[POINTERS_PER_BLOCK];
        if (!disk_read(node->i_block[13], pointers)) return false;
        uint32_t used = (count - SINGLE_END + POINTERS_PER_BLOCK - 1) / POINTERS_PER_BLOCK;
        for (uint32_t index = 0; index < used; ++index)
            if (!release_block(pointers[index])) return false;
        if (!release_block(node->i_block[13])) return false;
    }
    return true;
}

static bool free_node(uint32_t inode, const struct EXT2Inode *node) {
    if (inode == ROOT_INODE || !free_node_blocks(node)) return false;
    struct EXT2Inode zero;
    memset(&zero, 0, sizeof(zero));
    if (!store_node(inode, &zero)) return false;
    uint32_t group = inode_to_bgd(inode);
    bit_set(&inode_maps[group], inode_to_local(inode), false);
    ++groups.table[group].bg_free_inodes_count;
    ++superblock.s_free_inodes_count;
    if (node->i_mode == EXT2_S_IFDIR) --groups.table[group].bg_used_dirs_count;
    return true;
}

static int8_t delete_request(struct EXT2DriverRequest request) {
    if (!ready || !name_valid(request.name, request.name_len, false)) return -1;
    struct EXT2Inode parent, node;
    struct DirectoryLocation location;
    bool found;
    if (!valid_parent(request.parent_inode, &parent) ||
        !scan_directory(request.parent_inode, &parent, request.name, request.name_len, &location, &found, 0, false)) return 3;
    if (!found || location.entry.inode == ROOT_INODE) return 1;
    if (!load_node(location.entry.inode, &node) || !validate_node_blocks(&node, false)) return -1;
    if ((node.i_mode == EXT2_S_IFDIR) != request.is_directory) return 1;
    if ((location.entry.file_type == EXT2_FT_DIR) != (node.i_mode == EXT2_S_IFDIR)) return -1;
    if (node.i_mode == EXT2_S_IFDIR) {
        bool empty;
        if (!directory_empty_checked(location.entry.inode, &node, &empty)) return -1;
        if (!empty) return 2;
    }
    if (!remove_entry(&location) || !free_node(location.entry.inode, &node)) { ready = false; return -1; }
    return persist_metadata() ? 0 : -1;
}

int8_t delete(struct EXT2DriverRequest request) {
    if (!ready) return -1;
    transaction_begin();
    int8_t result = delete_request(request);
    transaction_finish(result == 0);
    return result;
}

/* Kit allocation helpers are low-level operations: callers must link the new
 * inode into its parent and call sync_node. Normal clients should use CRUD.
 */
uint32_t allocate_node(void) {
    if (!ready) return 0;
    uint32_t inode = reserve_inode();
    if (inode != 0 && !persist_metadata()) return 0;
    return inode;
}

void init_directory_table(struct EXT2Inode *node, uint32_t inode, uint32_t parent_inode) {
    if (!ready || node == 0 || !inode_allocated(inode) || !inode_allocated(parent_inode) ||
        node->i_blocks != 0 || superblock.s_free_blocks_count == 0) return;
    uint32_t block = reserve_block();
    if (block == 0) return;
    memset(node, 0, sizeof(*node));
    node->i_mode = EXT2_S_IFDIR; node->i_size = BLOCK_SIZE; node->i_blocks = 1; node->i_block[0] = block;
    if (!make_directory_data(block, inode, parent_inode) || !store_node(inode, node)) return;
    ++groups.table[inode_to_bgd(inode)].bg_used_dirs_count;
    (void)persist_metadata();
}

void allocate_node_blocks(void *ptr, struct EXT2Inode *node, uint32_t prefered_bgd) {
    (void)prefered_bgd; /* Global first fit is deterministic across groups. */
    if (!ready || node == 0 || ptr == 0 || node->i_size == 0) return;
    uint32_t count = data_count(node);
    if (count > MAX_DATA_BLOCKS || count > TOTAL_BLOCKS || physical_count(count) > superblock.s_free_blocks_count) return;
    for (uint32_t index = 0; index < 15; ++index) if (node->i_block[index] != 0) return;
    uint32_t copied = 0;
    for (uint32_t index = 0; index < count; ++index) {
        uint32_t block = reserve_block();
        if (block == 0 || !append_data_block(node, index, block)) { ready = false; return; }
        struct BlockBuffer buffer;
        uint32_t amount = node->i_size - copied;
        if (amount > BLOCK_SIZE) amount = BLOCK_SIZE;
        memset(&buffer, 0, sizeof(buffer));
        memcpy(buffer.buf, (const uint8_t *)ptr + copied, amount);
        if (!disk_write(block, &buffer)) return;
        copied += amount;
    }
    (void)persist_metadata();
}

void deallocate_node(uint32_t inode) {
    struct EXT2Inode node;
    if (!ready || inode == ROOT_INODE || !load_node(inode, &node) || !validate_node_blocks(&node, false)) return;
    if (free_node(inode, &node)) (void)persist_metadata();
}

/* deallocate_blocks accepts the kit's 15 locations and a DATA-block count.
 * The recursive helper's 'blocks' similarly counts data, not index sectors.
 */
static bool free_locations(const uint32_t *locations, uint32_t blocks, uint32_t depth, uint32_t *last_group) {
    uint32_t capacity = 1;
    for (uint32_t level = 0; level < depth; ++level) capacity *= POINTERS_PER_BLOCK;
    for (uint32_t index = 0; blocks != 0; ++index) {
        if (index >= POINTERS_PER_BLOCK || !data_block_valid(locations[index])) return false;
        uint32_t amount = blocks > capacity ? capacity : blocks;
        if (depth != 0) {
            uint32_t children[POINTERS_PER_BLOCK];
            if (!disk_read(locations[index], children) || !free_locations(children, amount, depth - 1, last_group)) return false;
        }
        if (!release_block(locations[index])) return false;
        if (last_group != 0) *last_group = locations[index] / BLOCKS_PER_GROUP;
        blocks -= amount;
    }
    return true;
}

void deallocate_blocks(void *loc, uint32_t blocks) {
    if (!ready || loc == 0 || blocks == 0 || blocks > MAX_DATA_BLOCKS) return;
    uint32_t locations[15];
    memcpy(locations, loc, sizeof(locations));
    uint32_t direct = blocks > DIRECT_BLOCKS ? DIRECT_BLOCKS : blocks;
    if (!free_locations(locations, direct, 0, 0)) { ready = false; return; }
    blocks -= direct;
    if (blocks != 0) {
        uint32_t single = blocks > POINTERS_PER_BLOCK ? POINTERS_PER_BLOCK : blocks;
        if (!free_locations(&locations[12], single, 1, 0)) { ready = false; return; }
        blocks -= single;
    }
    if (blocks != 0 && !free_locations(&locations[13], blocks, 2, 0)) { ready = false; return; }
    (void)persist_metadata();
}

uint32_t deallocate_block(uint32_t *locations, uint32_t blocks, struct BlockBuffer *bitmap,
                           uint32_t depth, uint32_t *last_bgd, bool bgd_loaded) {
    (void)bgd_loaded;
    if (!ready || locations == 0 || blocks == 0 || depth > 2 || blocks > MAX_DATA_BLOCKS) return GROUPS_COUNT;
    uint32_t last = GROUPS_COUNT;
    if (!free_locations(locations, blocks, depth, &last)) { ready = false; return GROUPS_COUNT; }
    if (last >= GROUPS_COUNT || !persist_metadata()) return GROUPS_COUNT;
    if (last_bgd != 0) *last_bgd = last;
    if (bitmap != 0) memcpy(bitmap, &block_maps[last], sizeof(*bitmap));
    return last;
}
