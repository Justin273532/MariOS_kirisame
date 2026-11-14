#include "header/memory/paging.h"
#include "header/stdlib/string.h"
#include "header/driver/disk.h"

#define PRESENT 1u
#define WRITABLE 2u
#define USER 4u
#define SWAPPED 0x200u
#define ADDRESS_MASK 0xFFFFF000u
#define DIRECT_TABLE_COUNT (SYSTEM_MEMORY_MB / 4u)

_Static_assert(sizeof(struct PageDirectoryEntryFlag) == 1, "PDE flags");
_Static_assert(sizeof(struct PageTableEntryFlag) == 1, "PTE flags");
_Static_assert(sizeof(struct PageDirectoryEntry) == 4, "32-bit PDE");
_Static_assert(sizeof(struct PageTableEntry) == 4, "32-bit PTE");
_Static_assert(sizeof(struct PageDirectory) == 4096, "page directory");
_Static_assert(sizeof(struct PageTable) == 4096, "page table");

/* The loader initializes these using physical addresses before enabling PG. */
struct PageDirectory _paging_kernel_page_directory;
struct PageTable _paging_kernel_page_table;
static struct PageTable direct_tables[DIRECT_TABLE_COUNT];
struct PageManagerState page_manager_state;
struct UserPage {
    struct PageDirectory *dir;
    uint32_t address;
    bool allocated;
};
static struct UserPage user_pages[PAGING_MAX_USER_PAGES];
static bool swap_slots[PAGING_SWAP_SLOTS];
static uint32_t memory_frames, replacement_cursor;
static bool swap_ready;
static struct PagingStatistics statistics;
static struct PageDirectory *page_directories[PAGING_DIRECTORY_TABLE_MAX_COUNT];
static uint32_t reserve_frame(void);
static void release_frame(uint32_t frame);

static uint32_t physical(const void *ptr) { return (uintptr_t)ptr - KERNEL_VIRTUAL_BASE; }
static void *direct(uint32_t frame) { return (void *)(KERNEL_VIRTUAL_BASE + frame * PAGE_FRAME_SIZE); }
void flush_single_tlb(void *addr) { __asm__ volatile("invlpg (%0)" : : "r"(addr) : "memory"); }
static uint32_t directory_slot(const struct PageDirectory *dir) {
    if (!dir) return PAGING_DIRECTORY_TABLE_MAX_COUNT;
    for (uint32_t i = 0; i < PAGING_DIRECTORY_TABLE_MAX_COUNT; ++i)
        if (page_directories[i] && page_directories[i] == dir) return i;
    return PAGING_DIRECTORY_TABLE_MAX_COUNT;
}
struct PageDirectory *paging_get_current_page_directory_addr(void) {
    uint32_t address;
    __asm__ volatile("mov %%cr3, %0" : "=r"(address));
    return direct((address & ADDRESS_MASK) / PAGE_FRAME_SIZE);
}
struct PageDirectory *paging_create_new_page_directory(void) {
    uint32_t slot = 1;
    while (slot < PAGING_DIRECTORY_TABLE_MAX_COUNT && page_directories[slot]) ++slot;
    if (slot == PAGING_DIRECTORY_TABLE_MAX_COUNT) return NULL;
    uint32_t frame = reserve_frame();
    if (!frame) return NULL;
    struct PageDirectory *dir = direct(frame);
    memset(dir, 0, sizeof(*dir));
    for (uint32_t i = 768; i < RECURSIVE_PAGE_DIRECTORY_INDEX; ++i)
        dir->table[i] = _paging_kernel_page_directory.table[i];
    dir->table[RECURSIVE_PAGE_DIRECTORY_INDEX].value =
        frame * PAGE_FRAME_SIZE | PRESENT | WRITABLE;
    page_directories[slot] = dir;
    return dir;
}
bool paging_free_page_directory(struct PageDirectory *dir) {
    uint32_t slot = directory_slot(dir);
    if (!slot || slot == PAGING_DIRECTORY_TABLE_MAX_COUNT ||
        paging_get_current_page_directory_addr() == dir) return false;
    for (uint32_t i = 0; i < PAGING_MAX_USER_PAGES; ++i)
        if (user_pages[i].allocated && user_pages[i].dir == dir &&
            !paging_free_user_page_frame(dir, (void *)user_pages[i].address)) return false;
    for (uint32_t i = 0; i < 768; ++i) {
        uint32_t entry = dir->table[i].value;
        if (entry & PRESENT)
            release_frame((entry & ADDRESS_MASK) / PAGE_FRAME_SIZE);
    }
    memset(dir, 0, sizeof(*dir));
    page_directories[slot] = NULL;
    release_frame(physical(dir) / PAGE_FRAME_SIZE);
    return true;
}
void paging_use_page_directory(struct PageDirectory *dir) {
    if (directory_slot(dir) == PAGING_DIRECTORY_TABLE_MAX_COUNT) return;
    uint32_t address = physical(dir);
    __asm__ volatile("mov %0, %%cr3" : : "r"(address) : "memory");
}
static uint32_t reserve_frame(void) {
    for (uint32_t i = KERNEL_RESERVED_PAGE_FRAME_COUNT; i < memory_frames; ++i) {
        if (!page_manager_state.page_frame_map[i]) {
            page_manager_state.page_frame_map[i] = true;
            --page_manager_state.free_page_frame_count;
            return i;
        }
    }
    return 0;
}
static void release_frame(uint32_t frame) {
    if (frame >= KERNEL_RESERVED_PAGE_FRAME_COUNT && frame < memory_frames &&
        page_manager_state.page_frame_map[frame]) {
        page_manager_state.page_frame_map[frame] = false;
        ++page_manager_state.free_page_frame_count;
    }
}
void paging_initialize(uint32_t bytes) {
    uint32_t maximum = SYSTEM_MEMORY_MB << 20;
    if (bytes > maximum) bytes = maximum;
    memory_frames = bytes / PAGE_FRAME_SIZE;
    statistics.memory_bytes = memory_frames * PAGE_FRAME_SIZE;
    for (uint32_t i = 0; i < PAGING_DIRECTORY_TABLE_MAX_COUNT; ++i)
        page_directories[i] = NULL;
    page_directories[0] = &_paging_kernel_page_directory;
    for (uint32_t i = 0; i < PAGE_FRAME_MAX_COUNT; ++i)
        page_manager_state.page_frame_map[i] = i < KERNEL_RESERVED_PAGE_FRAME_COUNT || i >= memory_frames;
    page_manager_state.free_page_frame_count = memory_frames > KERNEL_RESERVED_PAGE_FRAME_COUNT ?
        memory_frames - KERNEL_RESERVED_PAGE_FRAME_COUNT : 0;
    for (uint32_t t = 0; t < DIRECT_TABLE_COUNT; ++t) {
        for (uint32_t p = 0; p < PAGE_ENTRY_COUNT; ++p) {
            uint32_t frame = t * PAGE_ENTRY_COUNT + p;
            direct_tables[t].table[p].value = frame < memory_frames ?
                frame * PAGE_FRAME_SIZE | PRESENT | WRITABLE : 0;
        }
        _paging_kernel_page_directory.table[768 + t].value =
            physical(&direct_tables[t]) | PRESENT | WRITABLE;
    }
    _paging_kernel_page_directory.table[0].value = 0;
    _paging_kernel_page_directory.table[RECURSIVE_PAGE_DIRECTORY_INDEX].value =
        physical(&_paging_kernel_page_directory) | PRESENT | WRITABLE;
    __asm__ volatile("mov %0, %%cr3" : : "r"(physical(&_paging_kernel_page_directory)) : "memory");
}
bool paging_enable_swap(void) {
    swap_ready = disk_swap_capacity() >= PAGING_SWAP_SLOTS * 8u;
    return swap_ready;
}
struct PagingStatistics paging_statistics(void) { return statistics; }

static uint32_t acquire_frame(void);

static struct PageTable *lookup_table(struct PageDirectory *dir, uint32_t index) {
    uint32_t pde = dir->table[index].value;
    return (pde & PRESENT) ? direct((pde & ADDRESS_MASK) / PAGE_FRAME_SIZE) : NULL;
}
struct PageTable *paging_get_page_table(struct PageDirectory *dir, uint32_t index) {
    if (directory_slot(dir) == PAGING_DIRECTORY_TABLE_MAX_COUNT || index >= 768) return NULL;
    struct PageTable *table = lookup_table(dir, index);
    if (table != NULL) return table;
    /* Page-table frames remain resident. They must never be chosen as victims. */
    uint32_t frame = acquire_frame();
    if (!frame) return NULL;
    table = direct(frame);
    memset(table, 0, sizeof(*table));
    dir->table[index].value = frame * PAGE_FRAME_SIZE | PRESENT | WRITABLE | USER;
    flush_single_tlb((void *)(RECURSIVE_PAGE_TABLES_VIRTUAL_ADDRESS + index * PAGE_FRAME_SIZE));
    return table;
}
static struct PageTableEntry *lookup_entry(struct PageDirectory *dir, uint32_t address) {
    struct PageTable *table = lookup_table(dir, address >> 22);
    return table ? &table->table[(address >> 12) & 1023] : NULL;
}
void update_page_directory_entry(struct PageDirectory *dir, void *phys, void *virt,
                                 struct PageTableEntryFlag flag) {
    uint32_t address = (uintptr_t)virt;
    if (address >= KERNEL_VIRTUAL_BASE || ((uintptr_t)phys & 4095) || (address & 4095)) return;
    struct PageTable *table = paging_get_page_table(dir, address >> 22);
    if (!table) return;
    struct PageTableEntry *entry = &table->table[(address >> 12) & 1023];
    entry->value = (uintptr_t)phys;
    entry->flag = flag;
    flush_single_tlb(virt);
}
static uint32_t acquire_frame(void) {
    uint32_t frame = reserve_frame();
    if (frame || !swap_ready) return frame;
    uint32_t slot = 0;
    while (slot < PAGING_SWAP_SLOTS && swap_slots[slot]) ++slot;
    if (slot == PAGING_SWAP_SLOTS) return 0;
    /* FIFO replacement; only committed user data/code pages are evictable. */
    for (uint32_t n = 0; n < PAGING_MAX_USER_PAGES; ++n) {
        uint32_t index = replacement_cursor++ % PAGING_MAX_USER_PAGES;
        if (!user_pages[index].allocated) continue;
        struct PageTableEntry *entry = lookup_entry(user_pages[index].dir, user_pages[index].address);
        if (entry == NULL || !(entry->value & PRESENT)) continue;
        frame = (entry->value & ADDRESS_MASK) / PAGE_FRAME_SIZE;
        write_swap_blocks(direct(frame), slot * 8, 8);
        if (disk_has_error()) return 0; /* Leave the original mapping intact. */
        swap_slots[slot] = true;
        entry->value = slot * PAGE_FRAME_SIZE | SWAPPED | WRITABLE | USER;
        flush_single_tlb((void *)user_pages[index].address);
        --statistics.resident_pages;
        ++statistics.swapped_pages;
        ++statistics.swap_outs;
        return frame; /* Still reserved; ownership passes directly to caller. */
    }
    return 0;
}
bool paging_allocate_check(uint32_t amount) {
    uint32_t required_frames = amount / PAGE_FRAME_SIZE + (amount % PAGE_FRAME_SIZE != 0);
    return required_frames <= page_manager_state.free_page_frame_count;
}
bool paging_allocate_user_page_frame(struct PageDirectory *dir, void *virt) {
    uint32_t address = (uintptr_t)virt;
    if (directory_slot(dir) == PAGING_DIRECTORY_TABLE_MAX_COUNT ||
        address >= KERNEL_VIRTUAL_BASE || (address & 4095)) return false;
    uint32_t record = 0;
    while (record < PAGING_MAX_USER_PAGES &&
           (user_pages[record].allocated ||
            (user_pages[record].dir == dir && user_pages[record].address == address))) ++record;
    if (record == PAGING_MAX_USER_PAGES) return false;
    struct PageTable *table = paging_get_page_table(dir, address >> 22);
    if (!table) return false;
    struct PageTableEntry *entry = &table->table[(address >> 12) & 1023];
    if (entry->value) return false;
    uint32_t frame = acquire_frame();
    if (!frame) return false;
    memset(direct(frame), 0, PAGE_FRAME_SIZE);
    entry->value = frame * PAGE_FRAME_SIZE | PRESENT | WRITABLE | USER;
    user_pages[record] = (struct UserPage){dir, address, true};
    ++statistics.resident_pages;
    flush_single_tlb(virt);
    return true;
}
bool paging_free_user_page_frame(struct PageDirectory *dir, void *virt) {
    uint32_t address = (uintptr_t)virt;
    if (directory_slot(dir) == PAGING_DIRECTORY_TABLE_MAX_COUNT ||
        address >= KERNEL_VIRTUAL_BASE || (address & 4095)) return false;
    for (uint32_t i = 0; i < PAGING_MAX_USER_PAGES; ++i) {
        if (!user_pages[i].allocated || user_pages[i].dir != dir ||
            user_pages[i].address != address) continue;
        struct PageTableEntry *entry = lookup_entry(dir, address);
        if (!entry) return false;
        if (entry->value & PRESENT) {
            release_frame((entry->value & ADDRESS_MASK) / PAGE_FRAME_SIZE);
            --statistics.resident_pages;
        } else if (entry->value & SWAPPED) {
            swap_slots[entry->value >> 12] = false;
            --statistics.swapped_pages;
        }
        entry->value = 0;
        user_pages[i].allocated = false;
        user_pages[i].dir = NULL;
        user_pages[i].address = 0;
        bool active = paging_get_current_page_directory_addr() == dir;
        if (active) flush_single_tlb(virt);
        struct PageTable *table = lookup_table(dir, address >> 22);
        bool empty = true;
        for (uint32_t j = 0; j < PAGE_ENTRY_COUNT; ++j)
            if (table->table[j].value) { empty = false; break; }
        if (empty) {
            uint32_t table_frame = (dir->table[address >> 22].value & ADDRESS_MASK) / PAGE_FRAME_SIZE;
            dir->table[address >> 22].value = 0;
            release_frame(table_frame);
            if (active)
                __asm__ volatile("mov %0, %%cr3" : : "r"(physical(dir)) : "memory");
        }
        return true;
    }
    return false;
}
bool paging_user_buffer(const void *ptr, uint32_t size) {
    struct PageDirectory *dir = paging_get_current_page_directory_addr();
    uint32_t start = (uintptr_t)ptr;
    if (start >= KERNEL_VIRTUAL_BASE || size > KERNEL_VIRTUAL_BASE - start) return false;
    if (!size) return true;
    uint32_t end = start + size - 1;
    for (uint32_t address = start & ADDRESS_MASK;; address += PAGE_FRAME_SIZE) {
        struct PageTableEntry *entry = lookup_entry(dir, address);
        if (!entry || !(entry->value & USER) || !(entry->value & (PRESENT | SWAPPED))) return false;
        if (address >= (end & ADDRESS_MASK)) return true;
    }
}
bool paging_handle_page_fault(uint32_t address, uint32_t error) {
    /* Protection violations and unallocated pages are not demand allocations. */
    if ((error & 1) || address >= KERNEL_VIRTUAL_BASE) return false;
    struct PageDirectory *dir = paging_get_current_page_directory_addr();
    struct PageTableEntry *entry = lookup_entry(dir, address);
    if (!entry || !(entry->value & SWAPPED)) return false;
    uint32_t slot = entry->value >> 12;
    if (slot >= PAGING_SWAP_SLOTS || !swap_slots[slot]) return false;
    uint32_t frame = acquire_frame();
    if (!frame) return false;
    read_swap_blocks(direct(frame), slot * 8, 8);
    if (disk_has_error()) { release_frame(frame); return false; }
    entry->value = frame * PAGE_FRAME_SIZE | PRESENT | WRITABLE | USER;
    swap_slots[slot] = false;
    --statistics.swapped_pages;
    ++statistics.resident_pages;
    ++statistics.swap_ins;
    flush_single_tlb((void *)address);
    return true;
}
void paging_release_user_pages(void) {
    for (uint32_t i = 0; i < PAGING_MAX_USER_PAGES; ++i)
        if (user_pages[i].allocated && user_pages[i].dir == &_paging_kernel_page_directory)
            (void)paging_free_user_page_frame(&_paging_kernel_page_directory, (void *)user_pages[i].address);
    for (uint32_t i = 0; i < 768; ++i) {
        uint32_t entry = _paging_kernel_page_directory.table[i].value;
        if (entry & PRESENT) release_frame((entry & ADDRESS_MASK) / PAGE_FRAME_SIZE);
        _paging_kernel_page_directory.table[i].value = 0;
    }
    __asm__ volatile("mov %0, %%cr3" : : "r"(physical(&_paging_kernel_page_directory)) : "memory");
}
