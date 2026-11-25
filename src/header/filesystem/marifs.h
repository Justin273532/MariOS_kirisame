#ifndef _MARIFS_H
#define _MARIFS_H

#include <stdint.h>
#include <stdbool.h>
#include "header/driver/disk.h"
#include "header/filesystem/marifs_btree.h"

/* ============================================================================
 *  MariFS v1: Custom Extent-Based Non-EXT2 / Non-FAT32 Filesystem (64 MiB)
 *  with B+ Tree Indexing for O(log N) Lookup & Find
 * ============================================================================ */
#define MARIFS_MAGIC_0           0x4952414Du /* "MARI" */
#define MARIFS_MAGIC_1           0x31305346u /* "FS01" */
#define MARIFS_VERSION           1u

#define MARIFS_DISK_BYTES        (64u * 1024u * 1024u) /* 64 MiB */
#define MARIFS_TOTAL_BLOCKS      (MARIFS_DISK_BYTES / BLOCK_SIZE) /* 131072 sectors */
#define MARIFS_BITMAP_START      1u
#define MARIFS_BITMAP_BLOCKS     32u  /* 16384 bytes = 131072 bits */
#define MARIFS_ENTRY_TABLE_START 33u
#define MARIFS_MAX_ENTRIES       1024u
#define MARIFS_ENTRY_SIZE        128u
#define MARIFS_ENTRIES_PER_BLOCK (BLOCK_SIZE / MARIFS_ENTRY_SIZE) /* 4 */
#define MARIFS_ENTRY_BLOCKS      (MARIFS_MAX_ENTRIES / MARIFS_ENTRIES_PER_BLOCK) /* 256 */
#define MARIFS_DATA_START        (MARIFS_ENTRY_TABLE_START + MARIFS_ENTRY_BLOCKS) /* 289 */
#define MARIFS_ROOT_ID           1u
#define MARIFS_MAX_NAME_LEN      55u
#define MARIFS_DIRECT_EXTENTS    6u
#define MARIFS_INDIRECT_EXTENTS  64u  /* 64 * 8 bytes = 512 bytes per indirect extent block */

struct MariFSSuperblock {
    uint32_t magic0;
    uint32_t magic1;
    uint32_t version;
    uint32_t total_blocks;
    uint32_t entry_count;
    uint32_t bitmap_start;
    uint32_t bitmap_blocks;
    uint32_t entry_table_start;
    uint32_t entry_table_blocks;
    uint32_t data_start;
    uint32_t free_blocks;
    uint32_t free_entries;
    uint32_t root_id;
    uint32_t checksum;
    uint8_t  reserved[BLOCK_SIZE - 56u];
} __attribute__((packed));

struct MariFSExtent {
    uint32_t start_block;
    uint32_t block_count;
} __attribute__((packed));

/* Exactly 128 bytes: 4 entries per 512-byte sector.
 * Directly holds Bonus-mandated fields: name, filesize, is_present, parent_directory. */
struct MariFSEntry {
    uint8_t             is_present;       /* 0 = free, 1 = present */
    uint8_t             is_directory;     /* 0 = regular file, 1 = directory */
    uint8_t             name_len;         /* 1..55 */
    uint8_t             extent_count;     /* direct extents used (0..6) */
    uint32_t            entry_id;         /* 1..1023 (1 = root "/") */
    uint32_t            parent_directory; /* parent entry_id */
    uint32_t            filesize;         /* exact file size in bytes */
    uint32_t            indirect_extent_block; /* optional sector with up to 64 more extents */
    struct MariFSExtent extents[MARIFS_DIRECT_EXTENTS]; /* 48 bytes */
    char                name[56];         /* null-terminated entry name */
    uint32_t            _reserved;
} __attribute__((packed));

_Static_assert(sizeof(struct MariFSSuperblock) == BLOCK_SIZE, "MariFSSuperblock must be 512 B");
_Static_assert(sizeof(struct MariFSEntry) == MARIFS_ENTRY_SIZE, "MariFSEntry must be 128 B");

struct MariFSInfo {
    uint32_t total_blocks;
    uint32_t free_blocks;
    uint32_t total_entries;
    uint32_t used_entries;
    uint32_t btree_height;
    uint32_t btree_nodes;
    uint32_t btree_keys;
    uint32_t btree_last_hops;
};

/* Compatibility request/item types shared with user-space syscalls */
#define FS_FT_UNKNOWN  0u
#define FS_FT_REG_FILE 1u
#define FS_FT_DIR      2u

struct MariFSRequest {
    void    *buf;
    char    *name;
    uint8_t  name_len;
    uint32_t parent_inode;
    uint32_t buffer_size;
    bool     is_directory;
} __attribute__((packed));

struct MariFSDirItem {
    uint32_t inode;
    uint32_t size;
    uint8_t  file_type;
    uint8_t  name_len;
    char     name[256];
};

/* Initialization & Health */
bool   marifs_is_empty_storage(void);
void   marifs_create(void);
void   marifs_initialize(void);
bool   marifs_is_ready(void);
void   marifs_get_info(struct MariFSInfo *out);

/* CRUD & Directory Operations */
int8_t marifs_read(struct MariFSRequest request);
int8_t marifs_read_directory(struct MariFSRequest *request);
int8_t marifs_write(struct MariFSRequest *request);
int8_t marifs_delete(struct MariFSRequest request);
int8_t marifs_list(uint32_t parent_id, uint32_t index, struct MariFSDirItem *item);
int8_t marifs_lookup(struct MariFSRequest request, struct MariFSDirItem *item);
int8_t marifs_move(struct MariFSRequest source, uint32_t destination_parent,
                   const char *name, uint8_t name_len);

/* Fast Random-Access Streaming (for DOOM doom1.wad, Bad Apple video, wallpapers) */
int32_t marifs_read_offset(uint32_t entry_id, uint32_t offset, void *buf, uint32_t length);

/* B+ Tree Accelerated Global Find */
uint32_t marifs_btree_find(const char *name, uint8_t name_len,
                           uint32_t *out_entry_ids, uint32_t max_results);
bool     marifs_build_path(uint32_t entry_id, char *out_buf, uint32_t buf_size);

#endif
