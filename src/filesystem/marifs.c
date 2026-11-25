#include "header/filesystem/marifs.h"
#include "header/stdlib/string.h"

#ifdef MARIFS_HOST_BUILD
#include <stdlib.h>
static void *fs_alloc(size_t sz) { return calloc(1, sz); }
#else
#include "header/memory/kheap.h"
static void *fs_alloc(size_t sz) { return kzalloc(sz); }
#endif

static struct MariFSSuperblock superblock;
static uint8_t                 block_bitmap[MARIFS_BITMAP_BLOCKS * BLOCK_SIZE];
static uint8_t                 io_bounce[16u * BLOCK_SIZE];
static struct MariFSEntry     *entry_cache = NULL;
static bool                    fs_ready = false;

/* Two B+ Trees:
 * 1) name_btree: key = marifs_hash_name(name), value = entry_id -> O(log N) global find!
 * 2) dir_btree:  key = ((uint64_t)parent << 32) | (hash32(name)), value = entry_id -> O(log N) lookup! */
static struct BPTree           name_btree;
static struct BPTree           dir_btree;

static uint32_t compute_sb_checksum(const struct MariFSSuperblock *sb) {
    uint32_t words[13];
    memcpy(words, sb, sizeof(words));
    uint32_t acc = 0x9E3779B9u;
    for (uint32_t i = 0; i < 13u; ++i)
        acc = (acc * 33u) ^ words[i];
    return acc;
}

static uint64_t make_dir_key(uint32_t parent_id, const char *name, uint8_t name_len) {
    uint64_t h = marifs_hash_name(name, name_len);
    uint32_t h32 = (uint32_t)(h ^ (h >> 32));
    return ((uint64_t)parent_id << 32) | (uint64_t)h32;
}

static bool valid_name(const char *name, uint8_t len) {
    if (!name || len == 0 || len > MARIFS_MAX_NAME_LEN) return false;
    if ((len == 1 && name[0] == '.') || (len == 2 && name[0] == '.' && name[1] == '.'))
        return false;
    for (uint8_t i = 0; i < len; ++i) {
        if (name[i] == '/' || name[i] == '\0') return false;
    }
    return true;
}

static bool ensure_entry_cache(void) {
    if (entry_cache) return true;
    entry_cache = (struct MariFSEntry *)fs_alloc(MARIFS_MAX_ENTRIES * sizeof(struct MariFSEntry));
    return entry_cache != NULL;
}

static bool bitmap_test(uint32_t blk) {
    if (blk >= MARIFS_TOTAL_BLOCKS) return true;
    return (block_bitmap[blk >> 3] & (1u << (blk & 7u))) != 0;
}

static void bitmap_set(uint32_t blk) {
    if (blk >= MARIFS_TOTAL_BLOCKS) return;
    if (!bitmap_test(blk)) {
        block_bitmap[blk >> 3] |= (uint8_t)(1u << (blk & 7u));
        if (superblock.free_blocks > 0) superblock.free_blocks--;
    }
}

static void bitmap_clear(uint32_t blk) {
    if (blk < MARIFS_DATA_START || blk >= MARIFS_TOTAL_BLOCKS) return;
    if (bitmap_test(blk)) {
        block_bitmap[blk >> 3] &= (uint8_t)~(1u << (blk & 7u));
        superblock.free_blocks++;
    }
}

static bool sync_superblock(void) {
    superblock.checksum = compute_sb_checksum(&superblock);
    write_blocks(&superblock, 0, 1);
    return !disk_has_error();
}

static bool sync_bitmap(void) {
    write_blocks(block_bitmap, MARIFS_BITMAP_START, MARIFS_BITMAP_BLOCKS);
    return !disk_has_error();
}

static bool sync_entry_sector(uint32_t entry_id) {
    if (!entry_cache || entry_id >= MARIFS_MAX_ENTRIES) return false;
    uint32_t sec_idx = entry_id / MARIFS_ENTRIES_PER_BLOCK;
    uint32_t base = sec_idx * MARIFS_ENTRIES_PER_BLOCK;
    write_blocks(&entry_cache[base], MARIFS_ENTRY_TABLE_START + sec_idx, 1);
    return !disk_has_error();
}

static void rebuild_btrees(void) {
    bptree_clear(&name_btree);
    bptree_clear(&dir_btree);
    if (!entry_cache) return;
    for (uint32_t id = 1u; id < MARIFS_MAX_ENTRIES; ++id) {
        const struct MariFSEntry *e = &entry_cache[id];
        if (!e->is_present || e->name_len == 0) continue;
        if (id == MARIFS_ROOT_ID) continue;
        uint64_t nkey = marifs_hash_name(e->name, e->name_len);
        uint64_t dkey = make_dir_key(e->parent_directory, e->name, e->name_len);
        (void)bptree_insert(&name_btree, nkey, id);
        (void)bptree_insert(&dir_btree, dkey, id);
    }
}

static bool valid_superblock(const struct MariFSSuperblock *sb) {
    return sb->magic0 == MARIFS_MAGIC_0 &&
           sb->magic1 == MARIFS_MAGIC_1 &&
           sb->version == MARIFS_VERSION &&
           sb->total_blocks == MARIFS_TOTAL_BLOCKS &&
           sb->entry_count == MARIFS_MAX_ENTRIES &&
           sb->data_start == MARIFS_DATA_START &&
           sb->root_id == MARIFS_ROOT_ID &&
           sb->checksum == compute_sb_checksum(sb);
}

bool marifs_is_empty_storage(void) {
    struct MariFSSuperblock sb;
    read_blocks(&sb, 0, 1);
    if (disk_has_error()) return false;
    return !valid_superblock(&sb);
}

/*
 * Formats a blank 64 MiB disk image with a fresh MariFS filesystem. Initializes
 * the checksummed superblock, marks metadata sectors used in the block bitmap,
 * creates the root `/` entry (ID 1), flushes the entire entry table in 64-sector
 * batches, and initializes both in-memory B+ Tree indices.
 */
void marifs_create(void) {
    fs_ready = false;
    if (!ensure_entry_cache()) return;

    memset(&superblock, 0, sizeof(superblock));
    superblock.magic0 = MARIFS_MAGIC_0;
    superblock.magic1 = MARIFS_MAGIC_1;
    superblock.version = MARIFS_VERSION;
    superblock.total_blocks = MARIFS_TOTAL_BLOCKS;
    superblock.entry_count = MARIFS_MAX_ENTRIES;
    superblock.bitmap_start = MARIFS_BITMAP_START;
    superblock.bitmap_blocks = MARIFS_BITMAP_BLOCKS;
    superblock.entry_table_start = MARIFS_ENTRY_TABLE_START;
    superblock.entry_table_blocks = MARIFS_ENTRY_BLOCKS;
    superblock.data_start = MARIFS_DATA_START;
    superblock.free_blocks = MARIFS_TOTAL_BLOCKS - MARIFS_DATA_START;
    superblock.free_entries = MARIFS_MAX_ENTRIES - 2u; /* 0 unused, 1 = root */
    superblock.root_id = MARIFS_ROOT_ID;

    memset(block_bitmap, 0, sizeof(block_bitmap));
    for (uint32_t b = 0; b < MARIFS_DATA_START; ++b)
        block_bitmap[b >> 3] |= (uint8_t)(1u << (b & 7u));

    memset(entry_cache, 0, MARIFS_MAX_ENTRIES * sizeof(struct MariFSEntry));
    struct MariFSEntry *root = &entry_cache[MARIFS_ROOT_ID];
    root->is_present = 1;
    root->is_directory = 1;
    root->entry_id = MARIFS_ROOT_ID;
    root->parent_directory = MARIFS_ROOT_ID;
    root->name_len = 1;
    root->name[0] = '/';
    root->name[1] = '\0';

    if (!sync_superblock() || !sync_bitmap()) return;
    /* Write entry table in 64-sector batches */
    for (uint32_t off = 0; off < MARIFS_ENTRY_BLOCKS; off += 64u) {
        uint32_t cnt = MARIFS_ENTRY_BLOCKS - off;
        if (cnt > 64u) cnt = 64u;
        write_blocks(&entry_cache[off * MARIFS_ENTRIES_PER_BLOCK],
                     MARIFS_ENTRY_TABLE_START + off, (uint8_t)cnt);
        if (disk_has_error()) return;
    }

    rebuild_btrees();
    fs_ready = true;
}

/*
 * Mounts MariFS at boot (or inside the host inserter tool). Reads and verifies
 * the superblock checksum (formatting a clean filesystem if invalid), loads the
 * block bitmap and full entry table into `entry_cache`, confirms root integrity,
 * and rebuilds the in-memory name and directory B+ Trees.
 */
void marifs_initialize(void) {
    fs_ready = false;
    if (!ensure_entry_cache()) return;

    struct MariFSSuperblock sb;
    read_blocks(&sb, 0, 1);
    if (disk_has_error()) return;

    if (!valid_superblock(&sb)) {
        marifs_create();
        return;
    }

    superblock = sb;
    read_blocks(block_bitmap, MARIFS_BITMAP_START, MARIFS_BITMAP_BLOCKS);
    if (disk_has_error()) return;

    for (uint32_t off = 0; off < MARIFS_ENTRY_BLOCKS; off += 64u) {
        uint32_t cnt = MARIFS_ENTRY_BLOCKS - off;
        if (cnt > 64u) cnt = 64u;
        read_blocks(&entry_cache[off * MARIFS_ENTRIES_PER_BLOCK],
                    MARIFS_ENTRY_TABLE_START + off, (uint8_t)cnt);
        if (disk_has_error()) return;
    }

    if (!entry_cache[MARIFS_ROOT_ID].is_present || !entry_cache[MARIFS_ROOT_ID].is_directory) {
        marifs_create();
        return;
    }

    rebuild_btrees();
    fs_ready = true;
}

bool marifs_is_ready(void) { return fs_ready; }

void marifs_get_info(struct MariFSInfo *out) {
    if (!out) return;
    memset(out, 0, sizeof(*out));
    if (!fs_ready) return;
    out->total_blocks = superblock.total_blocks;
    out->free_blocks = superblock.free_blocks;
    out->total_entries = superblock.entry_count - 1u;
    out->used_entries = (superblock.entry_count - 1u) - superblock.free_entries;
    out->btree_height = name_btree.stats.height;
    out->btree_nodes = name_btree.stats.node_count;
    out->btree_keys = name_btree.stats.key_count;
    out->btree_last_hops = name_btree.stats.last_search_hops;
}

static bool is_valid_dir(uint32_t id) {
    return fs_ready && id >= MARIFS_ROOT_ID && id < MARIFS_MAX_ENTRIES &&
           entry_cache[id].is_present && entry_cache[id].is_directory;
}

/*
 * Resolves a single child `name` inside `parent_id` in O(log N) time. Handles
 * `.` and `..` directly, then queries `dir_btree` with `(parent_id, hash32(name))`
 * and checks exact name bytes against returned candidates to resolve any hash
 * collisions cleanly.
 */
static uint32_t find_child_entry(uint32_t parent_id, const char *name, uint8_t len) {
    if (!is_valid_dir(parent_id) || !name || !len) return 0;
    if (len == 1 && name[0] == '.') return parent_id;
    if (len == 2 && name[0] == '.' && name[1] == '.') return entry_cache[parent_id].parent_directory;
    if (len > MARIFS_MAX_NAME_LEN) return 0;

    /* O(log N) lookup via Directory B+ Tree! */
    uint64_t dkey = make_dir_key(parent_id, name, len);
    uint32_t candidates[16];
    uint32_t n = bptree_find_range(&dir_btree, dkey, dkey, candidates, 16u);
    for (uint32_t i = 0; i < n; ++i) {
        uint32_t cid = candidates[i];
        if (cid >= MARIFS_ROOT_ID && cid < MARIFS_MAX_ENTRIES) {
            const struct MariFSEntry *e = &entry_cache[cid];
            if (e->is_present && e->parent_directory == parent_id &&
                e->name_len == len && memcmp(e->name, name, len) == 0)
                return cid;
        }
    }
    return 0;
}

static bool has_children(uint32_t dir_id) {
    for (uint32_t id = 2u; id < MARIFS_MAX_ENTRIES; ++id) {
        if (entry_cache[id].is_present && entry_cache[id].parent_directory == dir_id)
            return true;
    }
    return false;
}

static uint32_t alloc_entry_slot(void) {
    for (uint32_t id = 2u; id < MARIFS_MAX_ENTRIES; ++id) {
        if (!entry_cache[id].is_present) return id;
    }
    return 0;
}

/*
 * Rollback helper that clears bitmap bits for direct extents, in-memory indirect
 * extents, and the indirect table sector itself whenever a write fails mid-way
 * before the indirect table is committed to disk.
 */
static void free_in_memory_extents(struct MariFSEntry *e,
                                   const struct MariFSExtent *ind, uint32_t ind_cnt) {
    for (uint8_t i = 0; i < e->extent_count && i < MARIFS_DIRECT_EXTENTS; ++i) {
        for (uint32_t k = 0; k < e->extents[i].block_count; ++k)
            bitmap_clear(e->extents[i].start_block + k);
    }
    if (ind) {
        for (uint32_t i = 0; i < ind_cnt && i < MARIFS_INDIRECT_EXTENTS; ++i) {
            for (uint32_t k = 0; k < ind[i].block_count; ++k)
                bitmap_clear(ind[i].start_block + k);
        }
    }
    if (e->indirect_extent_block >= MARIFS_DATA_START && e->indirect_extent_block < MARIFS_TOTAL_BLOCKS)
        bitmap_clear(e->indirect_extent_block);
    e->extent_count = 0;
    e->indirect_extent_block = 0;
}

/*
 * alloc_extents_for_file: Greedy contiguous block allocator for MariFS.
 * Scans the block bitmap (skipping full 0xFF bytes) for contiguous free runs
 * and records `(start_block, block_count)` extents (direct + optional 1-sector
 * indirect table), rolling back all allocated bits if allocation fails.
 */
static bool alloc_extents_for_file(struct MariFSEntry *e, uint32_t blocks_needed,
                                   struct MariFSExtent *indirect_out, uint32_t *indirect_cnt_out) {
    e->extent_count = 0;
    e->indirect_extent_block = 0;
    *indirect_cnt_out = 0;
    if (blocks_needed == 0) return true;
    if (blocks_needed > superblock.free_blocks) return false;

    uint32_t remain = blocks_needed;
    uint32_t cursor = MARIFS_DATA_START;
    while (remain > 0) {
        /* Find next free run (skip full 0xFF bitmap bytes 8 blocks at a time) */
        while (cursor < MARIFS_TOTAL_BLOCKS) {
            if ((cursor & 7u) == 0 && block_bitmap[cursor >> 3] == 0xFFu) {
                cursor += 8u;
                continue;
            }
            if (!bitmap_test(cursor)) break;
            ++cursor;
        }
        if (cursor >= MARIFS_TOTAL_BLOCKS) {
            free_in_memory_extents(e, indirect_out, *indirect_cnt_out);
            *indirect_cnt_out = 0;
            return false;
        }
        uint32_t start = cursor;
        uint32_t run = 0;
        while (cursor < MARIFS_TOTAL_BLOCKS && !bitmap_test(cursor) && run < remain) {
            ++cursor;
            ++run;
        }
        /* Mark run allocated */
        for (uint32_t i = 0; i < run; ++i) bitmap_set(start + i);

        if (e->extent_count < MARIFS_DIRECT_EXTENTS) {
            e->extents[e->extent_count].start_block = start;
            e->extents[e->extent_count].block_count = run;
            e->extent_count++;
        } else {
            if (*indirect_cnt_out >= MARIFS_INDIRECT_EXTENTS) {
                for (uint32_t i = 0; i < run; ++i) bitmap_clear(start + i);
                free_in_memory_extents(e, indirect_out, *indirect_cnt_out);
                *indirect_cnt_out = 0;
                return false;
            }
            indirect_out[*indirect_cnt_out].start_block = start;
            indirect_out[*indirect_cnt_out].block_count = run;
            (*indirect_cnt_out)++;
        }
        remain -= run;
    }

    if (*indirect_cnt_out > 0) {
        /* Allocate 1 sector for indirect extent table */
        uint32_t iblk = 0;
        for (uint32_t b = MARIFS_DATA_START; b < MARIFS_TOTAL_BLOCKS; ) {
            if ((b & 7u) == 0 && block_bitmap[b >> 3] == 0xFFu) {
                b += 8u;
                continue;
            }
            if (!bitmap_test(b)) { iblk = b; break; }
            ++b;
        }
        if (!iblk) {
            free_in_memory_extents(e, indirect_out, *indirect_cnt_out);
            *indirect_cnt_out = 0;
            return false;
        }
        bitmap_set(iblk);
        e->indirect_extent_block = iblk;
    }
    return true;
}

/*
 * Releases all data blocks belonging to a committed file entry during deletion.
 * Clears every direct extent in the block bitmap, loads the on-disk indirect
 * extent sector (if present) to free all overflow extents, and frees the
 * indirect sector itself.
 */
static void free_entry_extents(struct MariFSEntry *e) {
    for (uint8_t i = 0; i < e->extent_count && i < MARIFS_DIRECT_EXTENTS; ++i) {
        for (uint32_t k = 0; k < e->extents[i].block_count; ++k)
            bitmap_clear(e->extents[i].start_block + k);
    }
    if (e->indirect_extent_block >= MARIFS_DATA_START && e->indirect_extent_block < MARIFS_TOTAL_BLOCKS) {
        struct MariFSExtent ind[MARIFS_INDIRECT_EXTENTS];
        read_blocks(ind, e->indirect_extent_block, 1);
        if (!disk_has_error()) {
            for (uint32_t i = 0; i < MARIFS_INDIRECT_EXTENTS; ++i) {
                if (ind[i].block_count == 0) break;
                for (uint32_t k = 0; k < ind[i].block_count; ++k)
                    bitmap_clear(ind[i].start_block + k);
            }
        }
        bitmap_clear(e->indirect_extent_block);
    }
    e->extent_count = 0;
    e->indirect_extent_block = 0;
}

/*
 * marifs_read_offset: Random-access streaming reader for MariFS files.
 * Walks the file's direct (and optional indirect) extents to locate `offset`,
 * staging aligned 512B sector reads (up to 16 at a time) through `io_bounce`
 * so ATA I/O never page-faults on Ring-3 buffers while IRQs are masked.
 */
int32_t marifs_read_offset(uint32_t entry_id, uint32_t offset, void *buf, uint32_t length) {
    if (!fs_ready || entry_id < MARIFS_ROOT_ID || entry_id >= MARIFS_MAX_ENTRIES || !buf)
        return -1;
    const struct MariFSEntry *e = &entry_cache[entry_id];
    if (!e->is_present || e->is_directory) return -1;
    if (offset >= e->filesize || length == 0) return 0;
    uint32_t to_read = length;
    if (to_read > e->filesize - offset) to_read = e->filesize - offset;

    struct MariFSExtent ind[MARIFS_INDIRECT_EXTENTS];
    bool ind_loaded = false;
    uint32_t total_extents = e->extent_count;
    if (e->indirect_extent_block >= MARIFS_DATA_START) {
        read_blocks(ind, e->indirect_extent_block, 1);
        if (disk_has_error()) return -1;
        ind_loaded = true;
        for (uint32_t i = 0; i < MARIFS_INDIRECT_EXTENTS; ++i) {
            if (ind[i].block_count == 0) break;
            total_extents++;
        }
    }

    uint8_t *dst = (uint8_t *)buf;
    uint32_t done = 0;
    uint32_t cur_off = offset;
    uint8_t sec_buf[BLOCK_SIZE];

    /* Walk extents to reach cur_off */
    uint32_t ext_byte_start = 0;
    for (uint32_t ei = 0; ei < total_extents && done < to_read; ++ei) {
        struct MariFSExtent ex = (ei < MARIFS_DIRECT_EXTENTS) ? e->extents[ei]
                               : (ind_loaded ? ind[ei - MARIFS_DIRECT_EXTENTS] : (struct MariFSExtent){0, 0});
        uint32_t ext_bytes = ex.block_count * BLOCK_SIZE;
        if (cur_off >= ext_byte_start + ext_bytes) {
            ext_byte_start += ext_bytes;
            continue;
        }
        uint32_t in_ext = cur_off - ext_byte_start;
        uint32_t remain_in_ext = ext_bytes - in_ext;
        uint32_t want_here = to_read - done;
        if (want_here > remain_in_ext) want_here = remain_in_ext;

        /* Unaligned head */
        uint32_t mis = in_ext % BLOCK_SIZE;
        if (mis != 0) {
            uint32_t lba = ex.start_block + (in_ext / BLOCK_SIZE);
            read_blocks(sec_buf, lba, 1);
            if (disk_has_error()) return -1;
            uint32_t take = BLOCK_SIZE - mis;
            if (take > want_here) take = want_here;
            memcpy(dst + done, sec_buf + mis, take);
            done += take;
            in_ext += take;
            cur_off += take;
            want_here -= take;
        }
        /* Fast multi-sector aligned bulk read via kernel bounce buffer (cap at 16 sectors = 8 KiB) */
        while (want_here >= BLOCK_SIZE) {
            uint32_t lba = ex.start_block + (in_ext / BLOCK_SIZE);
            uint32_t whole = want_here / BLOCK_SIZE;
            if (whole > 16u) whole = 16u;
            read_blocks(io_bounce, lba, (uint8_t)whole);
            if (disk_has_error()) return -1;
            uint32_t chunk = whole * BLOCK_SIZE;
            memcpy(dst + done, io_bounce, chunk);
            done += chunk;
            in_ext += chunk;
            cur_off += chunk;
            want_here -= chunk;
        }
        /* Trailing partial sector */
        if (want_here > 0) {
            uint32_t lba = ex.start_block + (in_ext / BLOCK_SIZE);
            read_blocks(sec_buf, lba, 1);
            if (disk_has_error()) return -1;
            memcpy(dst + done, sec_buf, want_here);
            done += want_here;
            cur_off += want_here;
        }
        ext_byte_start += ext_bytes;
    }
    return (int32_t)done;
}

int8_t marifs_read(struct MariFSRequest request) {
    if (!fs_ready) return -1;
    if (!is_valid_dir(request.parent_inode)) return 4;
    uint32_t id = find_child_entry(request.parent_inode, request.name, request.name_len);
    if (!id) return 3;
    const struct MariFSEntry *e = &entry_cache[id];
    if (e->is_directory) return 1;
    if (request.buffer_size < e->filesize) return 2;
    if (e->filesize == 0) return 0;
    if (!request.buf) return -1;
    int32_t got = marifs_read_offset(id, 0, request.buf, e->filesize);
    return (got == (int32_t)e->filesize) ? 0 : -1;
}

int8_t marifs_read_directory(struct MariFSRequest *request) {
    if (!fs_ready || !request) return -1;
    if (!is_valid_dir(request->parent_inode)) return 3;
    uint32_t id = find_child_entry(request->parent_inode, request->name, request->name_len);
    if (!id) return 2;
    const struct MariFSEntry *e = &entry_cache[id];
    if (!e->is_directory) return 1;
    if (request->buf && request->buffer_size >= sizeof(struct MariFSEntry))
        memcpy(request->buf, e, sizeof(struct MariFSEntry));
    return 0;
}

/*
 * marifs_write: Creates a new file or directory in MariFS.
 * Allocates an entry slot and contiguous extents, stages payload writes through
 * `io_bounce` + writes any indirect extent block, syncs metadata (rolling back
 * on I/O failure), and inserts `(name_hash, id)` + `(dir_key, id)` into both B+ Trees.
 */
int8_t marifs_write(struct MariFSRequest *request) {
    if (!fs_ready || !request) return -1;
    if (!is_valid_dir(request->parent_inode)) return 2;
    if (!valid_name(request->name, request->name_len)) return -1;
    if (find_child_entry(request->parent_inode, request->name, request->name_len) != 0)
        return 1;
    if (!request->is_directory && request->buffer_size > 0 && !request->buf)
        return -1;

    uint32_t id = alloc_entry_slot();
    if (!id) return -1;

    struct MariFSEntry new_e;
    memset(&new_e, 0, sizeof(new_e));
    new_e.is_present = 1;
    new_e.is_directory = request->is_directory ? 1 : 0;
    new_e.name_len = request->name_len;
    new_e.entry_id = id;
    new_e.parent_directory = request->parent_inode;
    new_e.filesize = request->is_directory ? 0 : request->buffer_size;
    memcpy(new_e.name, request->name, request->name_len);
    new_e.name[request->name_len] = '\0';

    struct MariFSExtent ind[MARIFS_INDIRECT_EXTENTS];
    uint32_t ind_cnt = 0;
    memset(ind, 0, sizeof(ind));

    if (!request->is_directory && request->buffer_size > 0) {
        uint32_t blocks_needed = (request->buffer_size + BLOCK_SIZE - 1u) / BLOCK_SIZE;
        if (!alloc_extents_for_file(&new_e, blocks_needed, ind, &ind_cnt))
            return -1;
        /* Write file payload across allocated extents via kernel bounce buffer */
        const uint8_t *src = (const uint8_t *)request->buf;
        uint32_t written = 0;
        uint32_t total_ext = new_e.extent_count + ind_cnt;
        uint8_t tail_sec[BLOCK_SIZE];
        for (uint32_t ei = 0; ei < total_ext && written < request->buffer_size; ++ei) {
            struct MariFSExtent ex = (ei < MARIFS_DIRECT_EXTENTS) ? new_e.extents[ei]
                                                                  : ind[ei - MARIFS_DIRECT_EXTENTS];
            uint32_t remain_bytes = request->buffer_size - written;
            uint32_t ext_bytes = ex.block_count * BLOCK_SIZE;
            uint32_t here = (remain_bytes < ext_bytes) ? remain_bytes : ext_bytes;
            uint32_t full_secs = here / BLOCK_SIZE;
            uint32_t lba = ex.start_block;
            uint32_t done_secs = 0;
            while (done_secs < full_secs) {
                uint32_t chunk = full_secs - done_secs;
                if (chunk > 16u) chunk = 16u;
                memcpy(io_bounce, src + written, chunk * BLOCK_SIZE);
                write_blocks(io_bounce, lba + done_secs, (uint8_t)chunk);
                if (disk_has_error()) { free_in_memory_extents(&new_e, ind, ind_cnt); return -1; }
                written += chunk * BLOCK_SIZE;
                done_secs += chunk;
            }
            uint32_t rem = here % BLOCK_SIZE;
            if (rem > 0) {
                memset(tail_sec, 0, sizeof(tail_sec));
                memcpy(tail_sec, src + written, rem);
                write_blocks(tail_sec, lba + full_secs, 1);
                if (disk_has_error()) { free_in_memory_extents(&new_e, ind, ind_cnt); return -1; }
                written += rem;
            }
        }
        if (ind_cnt > 0 && new_e.indirect_extent_block >= MARIFS_DATA_START) {
            write_blocks(ind, new_e.indirect_extent_block, 1);
            if (disk_has_error()) { free_in_memory_extents(&new_e, ind, ind_cnt); return -1; }
        }
    }

    entry_cache[id] = new_e;
    if (superblock.free_entries > 0) superblock.free_entries--;
    if (!sync_entry_sector(id) || !sync_bitmap() || !sync_superblock()) {
        free_in_memory_extents(&entry_cache[id], ind, ind_cnt);
        memset(&entry_cache[id], 0, sizeof(entry_cache[id]));
        superblock.free_entries++;
        return -1;
    }

    uint64_t nkey = marifs_hash_name(new_e.name, new_e.name_len);
    uint64_t dkey = make_dir_key(new_e.parent_directory, new_e.name, new_e.name_len);
    (void)bptree_insert(&name_btree, nkey, id);
    (void)bptree_insert(&dir_btree, dkey, id);
    return 0;
}

/*
 * Deletes a file or empty directory from MariFS. Verifies entry type and ensures
 * directories have no remaining children, unlinks the entry from both B+ Trees,
 * returns file extents to the block bitmap, clears the entry slot, and flushes
 * the updated entry sector, bitmap, and superblock to disk.
 */
int8_t marifs_delete(struct MariFSRequest request) {
    if (!fs_ready) return -1;
    if (!is_valid_dir(request.parent_inode)) return 3;
    if (!valid_name(request.name, request.name_len)) return 1;
    uint32_t id = find_child_entry(request.parent_inode, request.name, request.name_len);
    if (!id || id == MARIFS_ROOT_ID) return 1;
    struct MariFSEntry *e = &entry_cache[id];
    if ((e->is_directory != 0) != request.is_directory) return 1;
    if (e->is_directory && has_children(id)) return 2;

    uint64_t nkey = marifs_hash_name(e->name, e->name_len);
    uint64_t dkey = make_dir_key(e->parent_directory, e->name, e->name_len);
    (void)bptree_remove(&name_btree, nkey, id);
    (void)bptree_remove(&dir_btree, dkey, id);

    if (!e->is_directory)
        free_entry_extents(e);

    memset(e, 0, sizeof(*e));
    superblock.free_entries++;
    if (!sync_entry_sector(id) || !sync_bitmap() || !sync_superblock())
        return -1;
    return 0;
}

int8_t marifs_list(uint32_t parent_id, uint32_t index, struct MariFSDirItem *item) {
    if (!is_valid_dir(parent_id) || !item) return -1;
    uint32_t seen = 0;
    for (uint32_t id = 2u; id < MARIFS_MAX_ENTRIES; ++id) {
        const struct MariFSEntry *e = &entry_cache[id];
        if (!e->is_present || e->parent_directory != parent_id) continue;
        if (seen == index) {
            item->inode = e->entry_id;
            item->size = e->filesize;
            item->file_type = e->is_directory ? FS_FT_DIR : FS_FT_REG_FILE;
            item->name_len = e->name_len;
            memcpy(item->name, e->name, e->name_len);
            item->name[e->name_len] = '\0';
            return 0;
        }
        ++seen;
    }
    return 1;
}

int8_t marifs_lookup(struct MariFSRequest request, struct MariFSDirItem *item) {
    if (!is_valid_dir(request.parent_inode) || !item || !request.name || !request.name_len)
        return -1;
    uint32_t id = find_child_entry(request.parent_inode, request.name, request.name_len);
    if (!id) return 1;
    const struct MariFSEntry *e = &entry_cache[id];
    item->inode = e->entry_id;
    item->size = e->filesize;
    item->file_type = e->is_directory ? FS_FT_DIR : FS_FT_REG_FILE;
    item->name_len = e->name_len;
    memcpy(item->name, e->name, e->name_len);
    item->name[e->name_len] = '\0';
    return 0;
}

/*
 * Moves or renames a file or directory across MariFS without copying data blocks.
 * Rejects name collisions and cycles (moving a directory into its own subtree),
 * commits the updated parent/name to disk (rolling back on I/O error), and
 * re-indexes the entry under its new keys in both B+ Trees.
 */
int8_t marifs_move(struct MariFSRequest source, uint32_t destination_parent,
                   const char *name, uint8_t name_len) {
    if (!fs_ready || !is_valid_dir(source.parent_inode) || !is_valid_dir(destination_parent))
        return -1;
    if (!valid_name(source.name, source.name_len) || !valid_name(name, name_len))
        return -1;
    uint32_t src_id = find_child_entry(source.parent_inode, source.name, source.name_len);
    if (!src_id || src_id == MARIFS_ROOT_ID) return 1;
    if (find_child_entry(destination_parent, name, name_len) != 0) return 2;

    struct MariFSEntry *e = &entry_cache[src_id];
    /* Prevent moving a directory into its own subtree */
    if (e->is_directory) {
        uint32_t cur = destination_parent;
        for (uint32_t depth = 0; depth < MARIFS_MAX_ENTRIES; ++depth) {
            if (cur == src_id) return -1;
            if (cur == MARIFS_ROOT_ID) break;
            cur = entry_cache[cur].parent_directory;
        }
    }

    uint32_t old_parent = e->parent_directory;
    uint8_t old_name_len = e->name_len;
    char old_name[56];
    memcpy(old_name, e->name, sizeof(old_name));

    uint64_t old_nkey = marifs_hash_name(old_name, old_name_len);
    uint64_t old_dkey = make_dir_key(old_parent, old_name, old_name_len);

    e->parent_directory = destination_parent;
    e->name_len = name_len;
    memcpy(e->name, name, name_len);
    e->name[name_len] = '\0';

    if (!sync_entry_sector(src_id)) {
        e->parent_directory = old_parent;
        e->name_len = old_name_len;
        memcpy(e->name, old_name, sizeof(old_name));
        return -1;
    }

    (void)bptree_remove(&name_btree, old_nkey, src_id);
    (void)bptree_remove(&dir_btree, old_dkey, src_id);

    uint64_t new_nkey = marifs_hash_name(e->name, e->name_len);
    uint64_t new_dkey = make_dir_key(e->parent_directory, e->name, e->name_len);
    (void)bptree_insert(&name_btree, new_nkey, src_id);
    (void)bptree_insert(&dir_btree, new_dkey, src_id);

    return 0;
}

/*
 * Searches the entire filesystem for all entries matching `name` in O(log N)
 * time via `name_btree`. Queries all duplicate values sharing the 64-bit FNV-1a
 * name hash, filters out hash collisions by comparing exact filename bytes, and
 * writes matching entry IDs into `out_entry_ids`.
 */
uint32_t marifs_btree_find(const char *name, uint8_t name_len,
                           uint32_t *out_entry_ids, uint32_t max_results) {
    if (!fs_ready || !name || !name_len || name_len > MARIFS_MAX_NAME_LEN || !out_entry_ids || !max_results)
        return 0;
    uint64_t key = marifs_hash_name(name, name_len);
    uint32_t raw[64];
    uint32_t cap = max_results < 64u ? max_results : 64u;
    uint32_t hits = bptree_find_range(&name_btree, key, key, raw, 64u);
    uint32_t out_n = 0;
    for (uint32_t i = 0; i < hits && out_n < cap; ++i) {
        uint32_t id = raw[i];
        if (id >= 2u && id < MARIFS_MAX_ENTRIES) {
            const struct MariFSEntry *e = &entry_cache[id];
            if (e->is_present && e->name_len == name_len && memcmp(e->name, name, name_len) == 0)
                out_entry_ids[out_n++] = id;
        }
    }
    return out_n;
}

/*
 * Reconstructs the full absolute path (e.g. `/bin/ls`) for `entry_id` by walking
 * `parent_directory` links up to `MARIFS_ROOT_ID`. Assembles segments backward
 * from the end of `out_buf` and shifts the finished NUL-terminated path to index 0.
 */
bool marifs_build_path(uint32_t entry_id, char *out_buf, uint32_t buf_size) {
    if (!fs_ready || !out_buf || buf_size < 2u || entry_id < MARIFS_ROOT_ID || entry_id >= MARIFS_MAX_ENTRIES)
        return false;
    if (!entry_cache[entry_id].is_present) return false;
    if (entry_id == MARIFS_ROOT_ID) {
        out_buf[0] = '/';
        out_buf[1] = '\0';
        return true;
    }
    uint32_t pos = buf_size - 1u;
    out_buf[pos] = '\0';
    uint32_t cur = entry_id;
    for (uint32_t depth = 0; depth < MARIFS_MAX_ENTRIES && cur != MARIFS_ROOT_ID; ++depth) {
        const struct MariFSEntry *e = &entry_cache[cur];
        if (!e->is_present || pos < (uint32_t)e->name_len + 1u) return false;
        pos -= e->name_len;
        memcpy(out_buf + pos, e->name, e->name_len);
        out_buf[--pos] = '/';
        cur = e->parent_directory;
    }
    memmove(out_buf, out_buf + pos, buf_size - pos);
    return true;
}
