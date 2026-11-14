#ifndef _PAGING_H
#define _PAGING_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

#ifndef SYSTEM_MEMORY_MB
#define SYSTEM_MEMORY_MB 128u
#endif
#define PAGE_ENTRY_COUNT 1024u
#define PAGE_FRAME_SIZE 0x1000u
#define KERNEL_VIRTUAL_BASE 0xC0000000u
#define KERNEL_RESERVED_PAGE_FRAME_COUNT (0x400000u / PAGE_FRAME_SIZE)
#define PAGE_FRAME_MAX_COUNT ((SYSTEM_MEMORY_MB << 20) / PAGE_FRAME_SIZE)
#define RECURSIVE_PAGE_TABLES_VIRTUAL_ADDRESS 0xFFC00000u
#define RECURSIVE_PAGE_DIRECTORY_INDEX 1023u
#define PAGING_MAX_USER_PAGES 8192u
#define PAGING_SWAP_SLOTS 8192u
#define PAGING_DIRECTORY_TABLE_MAX_COUNT 32u

struct PageDirectoryEntryFlag {
    uint8_t present_bit : 1, write_bit : 1, us_bit : 1, write_through : 1;
    uint8_t cache_disable : 1, accessed : 1, ignored : 1, use_pagesize_4_mb : 1;
} __attribute__((packed));
struct PageTableEntryFlag {
    uint8_t present_bit : 1, write_bit : 1, us_bit : 1, write_through : 1;
    uint8_t cache_disable : 1, accessed : 1, dirty : 1, page_attr_table : 1;
} __attribute__((packed));
struct PageDirectoryEntry {
    union {
        uint32_t value;
        struct {
            struct PageDirectoryEntryFlag flag;
            uint32_t available : 4;
            uint32_t page_table_base_address : 20;
        } __attribute__((packed));
    };
} __attribute__((packed));
struct PageTableEntry {
    union {
        uint32_t value;
        struct {
            struct PageTableEntryFlag flag;
            uint32_t global_page : 1, available : 3;
            uint32_t physical_page_base_address : 20;
        } __attribute__((packed));
    };
} __attribute__((packed));
struct PageDirectory {
    struct PageDirectoryEntry table[PAGE_ENTRY_COUNT];
} __attribute__((aligned(4096)));
struct PageTable {
    struct PageTableEntry table[PAGE_ENTRY_COUNT];
} __attribute__((aligned(4096)));
struct PageManagerState {
    bool page_frame_map[PAGE_FRAME_MAX_COUNT];
    uint32_t free_page_frame_count;
};
struct PagingStatistics {
    uint32_t memory_bytes, resident_pages, swapped_pages, swap_ins, swap_outs;
};
extern struct PageDirectory _paging_kernel_page_directory;
extern struct PageTable _paging_kernel_page_table;
extern struct PageManagerState page_manager_state;

/**
 * Create a page directory with the kernel higher-half mappings.
 * Returns NULL when the directory limit or physical memory is exhausted.
 */
struct PageDirectory *paging_create_new_page_directory(void);

/**
 * Free an inactive page directory and its page tables.
 * The kernel directory and active directory cannot be freed.
 */
bool paging_free_page_directory(struct PageDirectory *page_dir);

/** Activate a page directory previously created or initialized by paging. */
void paging_use_page_directory(struct PageDirectory *page_dir);
void paging_initialize(uint32_t memory_bytes);
bool paging_enable_swap(void);
struct PagingStatistics paging_statistics(void);
struct PageDirectory *paging_get_current_page_directory_addr(void);
struct PageTable *paging_get_page_table(struct PageDirectory *page_dir, uint32_t index);
void update_page_directory_entry(struct PageDirectory *page_dir, void *physical_addr,
                                 void *virtual_addr, struct PageTableEntryFlag flag);
void flush_single_tlb(void *virtual_addr);
bool paging_allocate_check(uint32_t amount);
bool paging_allocate_user_page_frame(struct PageDirectory *page_dir, void *virtual_addr);
bool paging_free_user_page_frame(struct PageDirectory *page_dir, void *virtual_addr);
bool paging_user_buffer(const void *ptr, uint32_t size);
bool paging_handle_page_fault(uint32_t address, uint32_t error_code);
void paging_release_user_pages(void);

#endif
