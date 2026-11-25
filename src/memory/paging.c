#include "header/memory/paging.h"
#include "header/stdlib/string.h"
#include "header/driver/disk.h"

#define PRESENT 1u
#define WRITABLE 2u
#define USER 4u
#define WRITE_THROUGH 8u
#define CACHE_DISABLE 16u
#define SWAPPED 0x200u
#define DEMAND_ZERO 0x400u
#define ADDRESS_MASK 0xFFFFF000u
#define DIRECT_TABLE_COUNT ((SYSTEM_MEMORY_MB + 3u) / 4u)
#define MMIO_PDE_START 960u /* 0xF0000000 */
#define MMIO_PDE_COUNT 32u  /* up to 128 MiB MMIO at 0xF0000000..0xF7FFFFFF */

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
static struct PageDirectory page_directory_list[PAGING_DIRECTORY_TABLE_MAX_COUNT] __attribute__((aligned(4096)));
static bool page_directory_used[PAGING_DIRECTORY_TABLE_MAX_COUNT];
static uint32_t mmio_next_virt = MMIO_PDE_START * 0x400000u;

struct PageManagerState page_manager_state;

struct UserPage {
    struct PageDirectory *owner;
    uint32_t address;
    bool allocated;
    bool resident;
    bool readonly;
    int32_t fifo_prev;
    int32_t fifo_next;
};

static struct UserPage user_pages[PAGING_MAX_USER_PAGES];
static uint32_t user_page_high_water = 0;
static uint32_t user_page_alloc_hint = 0;
static uint32_t frame_alloc_hint = KERNEL_RESERVED_PAGE_FRAME_COUNT;
static int32_t fifo_head = -1;
static int32_t fifo_tail = -1;
static bool swap_slots[PAGING_SWAP_SLOTS];
static uint32_t memory_frames;
static bool swap_ready;
static struct PagingStatistics statistics;

static uint32_t physical(const void *ptr) {
    return (uintptr_t)ptr - KERNEL_VIRTUAL_BASE;
}

static void *direct(uint32_t frame) {
    return (void *)(KERNEL_VIRTUAL_BASE + frame * PAGE_FRAME_SIZE);
}

uint32_t paging_virt_to_phys(const void *virt_addr) {
    return (uint32_t)((uintptr_t)virt_addr - KERNEL_VIRTUAL_BASE);
}

void flush_single_tlb(void *addr) {
    __asm__ volatile("invlpg (%0)" : : "r"(addr) : "memory");
}

struct PageDirectory *paging_get_current_page_directory_addr(void) {
    uint32_t current_phys;
    __asm__ volatile("mov %%cr3, %0" : "=r"(current_phys));
    return (struct PageDirectory *)(current_phys + KERNEL_VIRTUAL_BASE);
}

void paging_use_page_directory(struct PageDirectory *page_dir_virtual_addr) {
    if (!page_dir_virtual_addr) return;
    uint32_t phys = (uintptr_t)page_dir_virtual_addr;
    if (phys >= KERNEL_VIRTUAL_BASE)
        phys -= KERNEL_VIRTUAL_BASE;
    __asm__ volatile("mov %0, %%cr3" : : "r"(phys) : "memory");
}

static void fifo_push_tail(int32_t idx) {
    user_pages[idx].fifo_prev = fifo_tail;
    user_pages[idx].fifo_next = -1;
    if (fifo_tail != -1)
        user_pages[fifo_tail].fifo_next = idx;
    else
        fifo_head = idx;
    fifo_tail = idx;
}

static void fifo_remove(int32_t idx) {
    int32_t prev = user_pages[idx].fifo_prev;
    int32_t next = user_pages[idx].fifo_next;
    if (prev != -1)
        user_pages[prev].fifo_next = next;
    else if (fifo_head == idx)
        fifo_head = next;
    if (next != -1)
        user_pages[next].fifo_prev = prev;
    else if (fifo_tail == idx)
        fifo_tail = prev;
    user_pages[idx].fifo_prev = -1;
    user_pages[idx].fifo_next = -1;
}

/*
 * Claims one free 4 KiB physical RAM frame from `page_frame_map` using a
 * next-fit scan starting at `frame_alloc_hint` (wrapping past the kernel-reserved
 * zone if needed). Updates the free frame count and returns the frame index, or 0
 * when physical memory is completely full.
 */
static uint32_t reserve_frame(void) {
    if (page_manager_state.free_page_frame_count == 0) return 0;
    uint32_t start = frame_alloc_hint;
    if (start < KERNEL_RESERVED_PAGE_FRAME_COUNT || start >= memory_frames)
        start = KERNEL_RESERVED_PAGE_FRAME_COUNT;
    for (uint32_t i = start; i < memory_frames; ++i) {
        if (!page_manager_state.page_frame_map[i]) {
            page_manager_state.page_frame_map[i] = true;
            --page_manager_state.free_page_frame_count;
            frame_alloc_hint = i + 1u;
            return i;
        }
    }
    for (uint32_t i = KERNEL_RESERVED_PAGE_FRAME_COUNT; i < start; ++i) {
        if (!page_manager_state.page_frame_map[i]) {
            page_manager_state.page_frame_map[i] = true;
            --page_manager_state.free_page_frame_count;
            frame_alloc_hint = i + 1u;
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
        if (frame < frame_alloc_hint) frame_alloc_hint = frame;
    }
}

/*
 * Allocates a physically contiguous run of `frame_count` free 4 KiB frames in
 * `page_frame_map`, marks them used, zeroes the entire region through the
 * higher-half direct map, and returns its kernel virtual address (used for
 * kernel heap slabs and DMA/ring buffers).
 */
void *paging_alloc_kernel_frames(uint32_t frame_count) {
    if (!frame_count || frame_count > page_manager_state.free_page_frame_count)
        return NULL;
    uint32_t run_start = KERNEL_RESERVED_PAGE_FRAME_COUNT;
    uint32_t run_len = 0;
    for (uint32_t i = KERNEL_RESERVED_PAGE_FRAME_COUNT; i < memory_frames; ++i) {
        if (!page_manager_state.page_frame_map[i]) {
            if (run_len == 0) run_start = i;
            if (++run_len == frame_count) {
                for (uint32_t j = 0; j < frame_count; ++j)
                    page_manager_state.page_frame_map[run_start + j] = true;
                page_manager_state.free_page_frame_count -= frame_count;
                void *ptr = direct(run_start);
                memset(ptr, 0, frame_count * PAGE_FRAME_SIZE);
                return ptr;
            }
        } else {
            run_len = 0;
        }
    }
    return NULL;
}

/*
 * paging_alloc_isa_dma_frames: Allocates `frame_count` physically contiguous
 * frames strictly below 16 MiB (frame < 4096) and aligned so they never cross
 * a 64 KiB (16-frame) boundary—a hardware requirement for 8-bit/16-bit ISA DMA (SB16).
 */
void *paging_alloc_isa_dma_frames(uint32_t frame_count) {
    /* ISA 24-bit DMA requires phys < 16 MiB (frame < 4096) and must not cross a 64 KiB (16-frame) boundary. */
    if (!frame_count || frame_count > 16u) return NULL;
    uint32_t max_frame = memory_frames < 4096u ? memory_frames : 4096u;
    for (uint32_t base = (KERNEL_RESERVED_PAGE_FRAME_COUNT + 15u) & ~15u;
         base + frame_count <= max_frame; base += 16u) {
        bool ok = true;
        for (uint32_t j = 0; j < frame_count; ++j) {
            if (page_manager_state.page_frame_map[base + j]) { ok = false; break; }
        }
        if (ok) {
            for (uint32_t j = 0; j < frame_count; ++j)
                page_manager_state.page_frame_map[base + j] = true;
            page_manager_state.free_page_frame_count -= frame_count;
            void *ptr = direct(base);
            memset(ptr, 0, frame_count * PAGE_FRAME_SIZE);
            return ptr;
        }
    }
    return NULL;
}

void paging_free_kernel_frames(void *virt_addr, uint32_t frame_count) {
    if (!virt_addr || !frame_count) return;
    uintptr_t v = (uintptr_t)virt_addr;
    if (v < KERNEL_VIRTUAL_BASE) return;
    uint32_t start_frame = (uint32_t)((v - KERNEL_VIRTUAL_BASE) / PAGE_FRAME_SIZE);
    for (uint32_t i = 0; i < frame_count; ++i)
        release_frame(start_frame + i);
}

static void sync_kernel_mmio_pde_to_all(uint32_t pd_index) {
    uint32_t val = _paging_kernel_page_directory.table[pd_index].value;
    for (uint32_t i = 0; i < PAGING_DIRECTORY_TABLE_MAX_COUNT; ++i) {
        if (page_directory_used[i])
            page_directory_list[i].table[pd_index].value = val;
    }
}

/*
 * paging_map_mmio: Maps a physical Memory-Mapped I/O region (e.g., Bochs VBE
 * linear framebuffer) into the kernel's high MMIO virtual window (0xF0000000+)
 * with Write-Through enabled, syncing any new PDE to all active page directories.
 */
void *paging_map_mmio(uint32_t phys_addr, uint32_t size) {
    if (!size) return NULL;
    uint32_t phys_base = phys_addr & ADDRESS_MASK;
    uint32_t offset = phys_addr & (PAGE_FRAME_SIZE - 1u);
    uint32_t total = offset + size;
    uint32_t pages = (total + PAGE_FRAME_SIZE - 1u) / PAGE_FRAME_SIZE;
    uint32_t mmio_limit = (MMIO_PDE_START + MMIO_PDE_COUNT) * 0x400000u;
    if (mmio_next_virt + pages * PAGE_FRAME_SIZE > mmio_limit)
        return NULL;

    uint32_t virt_base = mmio_next_virt;
    for (uint32_t i = 0; i < pages; ++i) {
        uint32_t vaddr = virt_base + i * PAGE_FRAME_SIZE;
        uint32_t paddr = phys_base + i * PAGE_FRAME_SIZE;
        uint32_t pd_idx = vaddr >> 22;
        uint32_t pt_idx = (vaddr >> 12) & 1023u;
        struct PageTable *pt = NULL;
        if (_paging_kernel_page_directory.table[pd_idx].value & PRESENT) {
            pt = direct((_paging_kernel_page_directory.table[pd_idx].value & ADDRESS_MASK) / PAGE_FRAME_SIZE);
        } else {
            uint32_t pt_frame = reserve_frame();
            if (!pt_frame) return NULL;
            pt = direct(pt_frame);
            memset(pt, 0, sizeof(*pt));
            _paging_kernel_page_directory.table[pd_idx].value =
                (pt_frame * PAGE_FRAME_SIZE) | PRESENT | WRITABLE;
            sync_kernel_mmio_pde_to_all(pd_idx);
        }
        pt->table[pt_idx].value = paddr | PRESENT | WRITABLE | WRITE_THROUGH;
        flush_single_tlb((void *)vaddr);
    }
    mmio_next_virt += pages * PAGE_FRAME_SIZE;
    return (void *)(virt_base + offset);
}

/*
 * paging_initialize: Sets up the physical frame bitmap (reserving the first
 * 4 MiB for the kernel), direct-maps all physical RAM into the higher half
 * starting at 0xC0000000 (PDE 768+), removes the temporary boot identity map
 * at PDE 0, and loads `_paging_kernel_page_directory` into CR3.
 */
void paging_initialize(uint32_t bytes) {
    uint32_t maximum = SYSTEM_MEMORY_MB << 20;
    if (bytes > maximum) bytes = maximum;
    memory_frames = bytes / PAGE_FRAME_SIZE;
    statistics = (struct PagingStatistics){.memory_bytes = memory_frames * PAGE_FRAME_SIZE};
    user_page_high_water = 0;
    user_page_alloc_hint = 0;
    frame_alloc_hint = KERNEL_RESERVED_PAGE_FRAME_COUNT;
    fifo_head = -1;
    fifo_tail = -1;
    mmio_next_virt = MMIO_PDE_START * 0x400000u;
    memset(user_pages, 0, sizeof(user_pages));
    memset(swap_slots, 0, sizeof(swap_slots));
    memset(page_directory_used, 0, sizeof(page_directory_used));
    for (uint32_t i = 0; i < PAGE_FRAME_MAX_COUNT; ++i)
        page_manager_state.page_frame_map[i] = i < KERNEL_RESERVED_PAGE_FRAME_COUNT || i >= memory_frames;
    page_manager_state.free_page_frame_count = memory_frames > KERNEL_RESERVED_PAGE_FRAME_COUNT ?
        memory_frames - KERNEL_RESERVED_PAGE_FRAME_COUNT : 0;
    for (uint32_t t = 0; t < DIRECT_TABLE_COUNT; ++t) {
        for (uint32_t p = 0; p < PAGE_ENTRY_COUNT; ++p) {
            uint32_t frame = t * PAGE_ENTRY_COUNT + p;
            direct_tables[t].table[p].value = frame < memory_frames ?
                (frame * PAGE_FRAME_SIZE | PRESENT | WRITABLE) : 0;
        }
        _paging_kernel_page_directory.table[768 + t].value =
            physical(&direct_tables[t]) | PRESENT | WRITABLE;
    }
    for (uint32_t i = MMIO_PDE_START; i < MMIO_PDE_START + MMIO_PDE_COUNT; ++i)
        _paging_kernel_page_directory.table[i].value = 0;
    _paging_kernel_page_directory.table[0].value = 0;
    paging_use_page_directory(&_paging_kernel_page_directory);
}

bool paging_enable_swap(void) {
    swap_ready = disk_swap_capacity() >= PAGING_SWAP_SLOTS * 8u;
    return swap_ready;
}

struct PagingStatistics paging_statistics(void) {
    return statistics;
}

static uint32_t acquire_frame(void);

static struct PageTable *lookup_table(struct PageDirectory *dir, uint32_t index) {
    if (!dir || index >= 768) return NULL;
    uint32_t pde = dir->table[index].value;
    return (pde & PRESENT) ? direct((pde & ADDRESS_MASK) / PAGE_FRAME_SIZE) : NULL;
}

/*
 * paging_get_page_table: Returns the 4 KiB PageTable for `dir->table[index]`,
 * allocating and zeroing a new resident page-table frame if one doesn't exist yet.
 */
struct PageTable *paging_get_page_table(struct PageDirectory *dir, uint32_t index) {
    if (!dir || index >= 768) return NULL;
    struct PageTable *table = lookup_table(dir, index);
    if (table != NULL) return table;
    /* Page-table frames remain resident. They must never be chosen as victims. */
    uint32_t frame = acquire_frame();
    if (!frame) return NULL;
    table = direct(frame);
    memset(table, 0, sizeof(*table));
    dir->table[index].value = frame * PAGE_FRAME_SIZE | PRESENT | WRITABLE | USER;
    if (dir == paging_get_current_page_directory_addr())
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
    if (!dir || address >= KERNEL_VIRTUAL_BASE || ((uintptr_t)phys & 4095) || (address & 4095)) return;
    struct PageTable *table = paging_get_page_table(dir, address >> 22);
    if (!table) return;
    struct PageTableEntry *entry = &table->table[(address >> 12) & 1023];
    entry->value = (uintptr_t)phys;
    entry->flag = flag;
    if (dir == paging_get_current_page_directory_addr())
        flush_single_tlb(virt);
}

/*
 * acquire_frame: Returns a free 4 KiB physical frame. If RAM is full and swap
 * is enabled, evicts the oldest resident user page (FIFO) to the swap disk,
 * replaces its PTE with a SWAPPED marker + slot index, and reuses its frame.
 */
static uint32_t acquire_frame(void) {
    uint32_t frame = reserve_frame();
    if (frame || !swap_ready) return frame;
    uint32_t slot = 0;
    while (slot < PAGING_SWAP_SLOTS && swap_slots[slot]) ++slot;
    if (slot == PAGING_SWAP_SLOTS) return 0;

    /* True FIFO replacement: evict the oldest resident user page at fifo_head. */
    int32_t victim_idx = fifo_head;
    while (victim_idx != -1) {
        struct UserPage *victim = &user_pages[victim_idx];
        int32_t next = victim->fifo_next;
        struct PageTableEntry *entry = lookup_entry(victim->owner, victim->address);
        if (!victim->allocated || !victim->resident || entry == NULL || !(entry->value & PRESENT)) {
            fifo_remove(victim_idx);
            victim->resident = false;
            victim_idx = next;
            continue;
        }
        frame = (entry->value & ADDRESS_MASK) / PAGE_FRAME_SIZE;
        write_swap_blocks(direct(frame), slot * 8, 8);
        if (disk_has_error()) return 0; /* Leave the original mapping intact. */
        swap_slots[slot] = true;
        uint32_t rw_bit = victim->readonly ? 0u : WRITABLE;
        entry->value = slot * PAGE_FRAME_SIZE | SWAPPED | rw_bit | USER;
        victim->resident = false;
        fifo_remove(victim_idx);
        if (victim->owner == paging_get_current_page_directory_addr())
            flush_single_tlb((void *)victim->address);
        --statistics.resident_pages;
        ++statistics.swapped_pages;
        ++statistics.swap_outs;
        return frame; /* Still reserved; ownership passes directly to caller. */
    }
    return 0;
}

static uint32_t find_free_user_page_slot(void) {
    uint32_t start = user_page_alloc_hint < PAGING_MAX_USER_PAGES ? user_page_alloc_hint : 0u;
    for (uint32_t i = start; i < PAGING_MAX_USER_PAGES; ++i) {
        if (!user_pages[i].allocated) {
            user_page_alloc_hint = i + 1u;
            if (i + 1u > user_page_high_water) user_page_high_water = i + 1u;
            return i;
        }
    }
    for (uint32_t i = 0; i < start; ++i) {
        if (!user_pages[i].allocated) {
            user_page_alloc_hint = i + 1u;
            if (i + 1u > user_page_high_water) user_page_high_water = i + 1u;
            return i;
        }
    }
    return PAGING_MAX_USER_PAGES;
}

/*
 * Reclaims a 4 KiB user page table once every PTE inside `dir->table[pd_index]`
 * has been cleared. Zeroes the parent PDE, returns the page-table frame to the
 * physical allocator, and reloads CR3 if `dir` is currently active so long-lived
 * processes do not leak page-table memory.
 */
static void maybe_reclaim_empty_page_table(struct PageDirectory *dir, uint32_t pd_index) {
    struct PageTable *table = lookup_table(dir, pd_index);
    if (!table) return;
    for (uint32_t j = 0; j < PAGE_ENTRY_COUNT; ++j)
        if (table->table[j].value) return;
    uint32_t table_frame = (dir->table[pd_index].value & ADDRESS_MASK) / PAGE_FRAME_SIZE;
    dir->table[pd_index].value = 0;
    release_frame(table_frame);
    if (dir == paging_get_current_page_directory_addr())
        paging_use_page_directory(dir);
}

bool paging_allocate_check(uint32_t amount) {
    uint32_t required_frames = amount / PAGE_FRAME_SIZE + (amount % PAGE_FRAME_SIZE != 0);
    uint32_t available = page_manager_state.free_page_frame_count;
    if (swap_ready && statistics.swapped_pages < PAGING_SWAP_SLOTS) {
        uint32_t free_swap = PAGING_SWAP_SLOTS - statistics.swapped_pages;
        if (UINT32_MAX - available < free_swap)
            available = UINT32_MAX;
        else
            available += free_swap;
    }
    return required_frames <= available;
}

/*
 * paging_allocate_user_page_frame: Eagerly allocates and zeroes one 4 KiB
 * physical frame, maps it at `virt` in `dir` with PRESENT|WRITABLE|USER, and
 * registers it in the `user_pages` FIFO list for potential swap-out later.
 */
bool paging_allocate_user_page_frame(struct PageDirectory *dir, void *virt) {
    uint32_t address = (uintptr_t)virt;
    if (!dir || address >= KERNEL_VIRTUAL_BASE || (address & 4095)) return false;
    uint32_t record = find_free_user_page_slot();
    if (record == PAGING_MAX_USER_PAGES) return false;
    uint32_t pd_index = address >> 22;
    bool had_table = (dir->table[pd_index].value & PRESENT) != 0;
    struct PageTable *table = paging_get_page_table(dir, pd_index);
    if (!table) return false;
    struct PageTableEntry *entry = &table->table[(address >> 12) & 1023];
    if (entry->value) return false;
    uint32_t frame = acquire_frame();
    if (!frame) {
        if (!had_table) maybe_reclaim_empty_page_table(dir, pd_index);
        return false;
    }
    memset(direct(frame), 0, PAGE_FRAME_SIZE);
    entry->value = frame * PAGE_FRAME_SIZE | PRESENT | WRITABLE | USER;
    user_pages[record] = (struct UserPage){
        .owner = dir,
        .address = address,
        .allocated = true,
        .resident = true,
        .readonly = false,
        .fifo_prev = -1,
        .fifo_next = -1,
    };
    fifo_push_tail((int32_t)record);
    ++statistics.resident_pages;
    if (dir == paging_get_current_page_directory_addr())
        flush_single_tlb(virt);
    return true;
}

/*
 * Write-protects a single user page by clearing the hardware WRITABLE bit in its
 * PTE and setting `readonly = true` in `user_pages` so the restriction survives
 * swap-out/swap-in cycles (used for MXEF `.text` and `.rodata`), then flushes
 * the TLB entry when modifying the active address space.
 */
bool paging_set_user_page_readonly(struct PageDirectory *dir, void *virt) {
    uint32_t address = (uintptr_t)virt;
    if (!dir || address >= KERNEL_VIRTUAL_BASE || (address & 4095)) return false;
    struct PageTableEntry *entry = lookup_entry(dir, address);
    if (!entry || !(entry->value & (PRESENT | SWAPPED))) return false;
    entry->value &= ~WRITABLE;
    for (uint32_t i = 0; i < user_page_high_water; ++i) {
        if (user_pages[i].allocated && user_pages[i].owner == dir && user_pages[i].address == address) {
            user_pages[i].readonly = true;
            break;
        }
    }
    if ((entry->value & PRESENT) && dir == paging_get_current_page_directory_addr())
        flush_single_tlb(virt);
    return true;
}

/*
 * paging_reserve_user_demand_page: Marks a user virtual page as DEMAND_ZERO
 * (PRESENT=0) without allocating a physical frame yet. A physical frame is
 * lazily allocated & zeroed on first access inside `paging_handle_page_fault()`.
 */
bool paging_reserve_user_demand_page(struct PageDirectory *dir, void *virt) {
    uint32_t address = (uintptr_t)virt;
    if (!dir || address >= KERNEL_VIRTUAL_BASE || (address & 4095)) return false;
    struct PageTable *table = paging_get_page_table(dir, address >> 22);
    if (!table) return false;
    struct PageTableEntry *entry = &table->table[(address >> 12) & 1023];
    if (entry->value) return false;
    entry->value = DEMAND_ZERO | WRITABLE | USER;
    if (dir == paging_get_current_page_directory_addr())
        flush_single_tlb(virt);
    return true;
}

/*
 * Unmaps one 4 KiB user virtual page from `dir` across all three backing states:
 * clears DEMAND_ZERO placeholders directly, releases physical RAM frames for
 * PRESENT pages, or frees disk swap slots for SWAPPED pages. Unlinks the page
 * from the FIFO queue, flushes the TLB, and reclaims now-empty page tables.
 */
bool paging_free_user_page_frame(struct PageDirectory *dir, void *virt) {
    uint32_t address = (uintptr_t)virt;
    if (!dir || address >= KERNEL_VIRTUAL_BASE || (address & 4095)) return false;
    struct PageTableEntry *entry = lookup_entry(dir, address);
    if (!entry || !entry->value) return false;

    if (entry->value & DEMAND_ZERO) {
        entry->value = 0;
        if (dir == paging_get_current_page_directory_addr())
            flush_single_tlb(virt);
        maybe_reclaim_empty_page_table(dir, address >> 22);
        return true;
    }

    for (uint32_t i = 0; i < user_page_high_water; ++i) {
        if (!user_pages[i].allocated || user_pages[i].owner != dir || user_pages[i].address != address)
            continue;
        if (entry->value & PRESENT) {
            release_frame((entry->value & ADDRESS_MASK) / PAGE_FRAME_SIZE);
            --statistics.resident_pages;
        } else if (entry->value & SWAPPED) {
            swap_slots[entry->value >> 12] = false;
            --statistics.swapped_pages;
        }
        if (user_pages[i].resident)
            fifo_remove((int32_t)i);
        entry->value = 0;
        user_pages[i].allocated = false;
        user_pages[i].resident = false;
        user_pages[i].readonly = false;
        user_pages[i].owner = NULL;
        if (i < user_page_alloc_hint) user_page_alloc_hint = i;
        while (user_page_high_water > 0 && !user_pages[user_page_high_water - 1u].allocated)
            --user_page_high_water;
        if (dir == paging_get_current_page_directory_addr())
            flush_single_tlb(virt);
        maybe_reclaim_empty_page_table(dir, address >> 22);
        return true;
    }
    return false;
}

/*
 * paging_user_buffer_ex: Security check for syscalls — walks every 4 KiB page
 * spanned by [ptr, ptr+size) in the current page directory and verifies it is
 * below KERNEL_VIRTUAL_BASE, marked USER, backed (PRESENT, SWAPPED, or
 * DEMAND_ZERO), and WRITABLE when `require_writable` is true (prevents CR0.WP #PF).
 */
bool paging_user_buffer_ex(const void *ptr, uint32_t size, bool require_writable) {
    uint32_t start = (uintptr_t)ptr;
    if (start >= KERNEL_VIRTUAL_BASE || size > KERNEL_VIRTUAL_BASE - start) return false;
    if (!size) return true;
    struct PageDirectory *dir = paging_get_current_page_directory_addr();
    uint32_t end = start + size - 1;
    for (uint32_t address = start & ADDRESS_MASK;; address += PAGE_FRAME_SIZE) {
        struct PageTableEntry *entry = lookup_entry(dir, address);
        if (!entry || !(entry->value & USER) || !(entry->value & (PRESENT | SWAPPED | DEMAND_ZERO)))
            return false;
        if (require_writable && !(entry->value & WRITABLE))
            return false;
        if (address >= (end & ADDRESS_MASK)) return true;
    }
}

bool paging_user_buffer(const void *ptr, uint32_t size) {
    return paging_user_buffer_ex(ptr, size, false);
}

bool paging_user_buffer_write(void *ptr, uint32_t size) {
    return paging_user_buffer_ex(ptr, size, true);
}

/*
 * Validates a NUL-terminated Ring-3 string up to `max_len` bytes before the
 * kernel reads it. Checks every crossed 4 KiB page in the active page directory
 * to confirm USER + backed status, stopping kernel faults or reads that cross
 * into higher-half kernel memory.
 */
bool paging_user_cstring(const char *str, uint32_t max_len, uint32_t *out_len) {
    if (!str) return false;
    uint32_t base = (uintptr_t)str;
    if (base >= KERNEL_VIRTUAL_BASE) return false;
    struct PageDirectory *dir = paging_get_current_page_directory_addr();
    uint32_t last_page = 0xFFFFFFFFu;
    for (uint32_t len = 0; len <= max_len; ++len) {
        if (len >= KERNEL_VIRTUAL_BASE - base) return false;
        uint32_t addr = base + len;
        uint32_t page = addr & ADDRESS_MASK;
        if (page != last_page) {
            struct PageTableEntry *entry = lookup_entry(dir, page);
            if (!entry || !(entry->value & USER) || !(entry->value & (PRESENT | SWAPPED | DEMAND_ZERO)))
                return false;
            last_page = page;
        }
        if (str[len] == '\0') {
            if (out_len) *out_len = len;
            return true;
        }
    }
    return false;
}

/*
 * paging_handle_page_fault: Handles #PF (INT 14) for non-present user pages.
 * - DEMAND_ZERO: allocates a fresh zeroed frame and maps it PRESENT|WRITABLE|USER.
 * - SWAPPED: acquires a frame (possibly evicting another page), reads the 8
 *   sectors (4 KiB) back from the swap disk, and restores its R/W permission.
 * Returns false on protection violations (error bit 0) or unmapped addresses.
 */
bool paging_handle_page_fault(uint32_t address, uint32_t error) {
    /* Protection violations (bit 0 = Present) and kernel addresses are fatal faults. */
    if ((error & 1) || address >= KERNEL_VIRTUAL_BASE) return false;
    struct PageDirectory *dir = paging_get_current_page_directory_addr();
    uint32_t page_addr = address & ADDRESS_MASK;
    struct PageTableEntry *entry = lookup_entry(dir, page_addr);
    if (!entry) return false;

    if (entry->value & DEMAND_ZERO) {
        uint32_t record = find_free_user_page_slot();
        if (record == PAGING_MAX_USER_PAGES) return false;
        uint32_t frame = acquire_frame();
        if (!frame) return false;
        memset(direct(frame), 0, PAGE_FRAME_SIZE);
        entry->value = frame * PAGE_FRAME_SIZE | PRESENT | WRITABLE | USER;
        user_pages[record] = (struct UserPage){
            .owner = dir,
            .address = page_addr,
            .allocated = true,
            .resident = true,
            .readonly = false,
            .fifo_prev = -1,
            .fifo_next = -1,
        };
        fifo_push_tail((int32_t)record);
        ++statistics.resident_pages;
        flush_single_tlb((void *)page_addr);
        return true;
    }

    if (!(entry->value & SWAPPED)) return false;
    uint32_t slot = entry->value >> 12;
    if (slot >= PAGING_SWAP_SLOTS || !swap_slots[slot]) return false;

    int32_t record = -1;
    for (uint32_t i = 0; i < user_page_high_water; ++i) {
        if (user_pages[i].allocated && user_pages[i].owner == dir && user_pages[i].address == page_addr) {
            record = (int32_t)i;
            break;
        }
    }
    if (record == -1) return false;

    uint32_t frame = acquire_frame();
    if (!frame) return false;
    read_swap_blocks(direct(frame), slot * 8, 8);
    if (disk_has_error()) {
        release_frame(frame);
        return false;
    }
    uint32_t rw_bit = user_pages[record].readonly ? 0u : WRITABLE;
    entry->value = frame * PAGE_FRAME_SIZE | PRESENT | rw_bit | USER;
    swap_slots[slot] = false;
    user_pages[record].resident = true;
    fifo_push_tail(record);
    --statistics.swapped_pages;
    ++statistics.resident_pages;
    ++statistics.swap_ins;
    flush_single_tlb((void *)page_addr);
    return true;
}

static void release_directory_user_pages(struct PageDirectory *dir) {
    if (!dir) return;
    for (uint32_t i = 0; i < user_page_high_water; ++i) {
        if (user_pages[i].allocated && user_pages[i].owner == dir)
            (void)paging_free_user_page_frame(dir, (void *)user_pages[i].address);
    }
    for (uint32_t i = 0; i < 768; ++i) {
        uint32_t entry = dir->table[i].value;
        if (entry & PRESENT) {
            release_frame((entry & ADDRESS_MASK) / PAGE_FRAME_SIZE);
            dir->table[i].value = 0;
        }
    }
    if (dir == paging_get_current_page_directory_addr())
        paging_use_page_directory(dir);
}

void paging_release_user_pages(void) {
    release_directory_user_pages(paging_get_current_page_directory_addr());
}

/*
 * paging_create_new_page_directory: Allocates a per-process PageDirectory,
 * copies the kernel's higher-half (768+) and MMIO (960+) mappings so syscalls
 * and IRQs work in any process context, and sets the recursive PDE at 1023.
 */
struct PageDirectory *paging_create_new_page_directory(void) {
    for (uint32_t i = 0; i < PAGING_DIRECTORY_TABLE_MAX_COUNT; ++i) {
        if (page_directory_used[i]) continue;
        page_directory_used[i] = true;
        struct PageDirectory *pd = &page_directory_list[i];
        memset(pd, 0, sizeof(*pd));
        for (uint32_t t = 0; t < DIRECT_TABLE_COUNT; ++t)
            pd->table[768 + t].value = _paging_kernel_page_directory.table[768 + t].value;
        for (uint32_t m = MMIO_PDE_START; m < MMIO_PDE_START + MMIO_PDE_COUNT; ++m)
            pd->table[m].value = _paging_kernel_page_directory.table[m].value;
        pd->table[RECURSIVE_PAGE_DIRECTORY_INDEX].value = physical(pd) | PRESENT | WRITABLE;
        return pd;
    }
    return NULL;
}

/*
 * Destroys a process's page directory during teardown. Switches CR3 back to
 * `_paging_kernel_page_directory` if `page_dir` is currently loaded, frees every
 * resident/swapped user page and page table, zeroes the directory slot, and
 * marks it available for future processes.
 */
bool paging_free_page_directory(struct PageDirectory *page_dir) {
    if (!page_dir) return false;
    for (uint32_t i = 0; i < PAGING_DIRECTORY_TABLE_MAX_COUNT; ++i) {
        if (&page_directory_list[i] != page_dir || !page_directory_used[i]) continue;
        if (paging_get_current_page_directory_addr() == page_dir)
            paging_use_page_directory(&_paging_kernel_page_directory);
        release_directory_user_pages(page_dir);
        memset(page_dir, 0, sizeof(*page_dir));
        page_directory_used[i] = false;
        return true;
    }
    return false;
}
