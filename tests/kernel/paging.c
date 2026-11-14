#include "test_support.h"
#include "header/memory/paging.h"
#define TEST_PAGES 1536u
#define TEST_BASE 0x10000000u
static uint32_t pattern(uint32_t page, uint32_t word, uint32_t round) {
    return 0xA53C1907u ^ page * 7919u ^ word * 104729u ^ round * 0x1234567u;
}
void kernel_test_run(void) {
    uint32_t cr0, cr3, cr4;
    __asm__ volatile("mov %%cr0,%0" : "=r"(cr0));
    __asm__ volatile("mov %%cr3,%0" : "=r"(cr3));
    __asm__ volatile("mov %%cr4,%0" : "=r"(cr4));
    require((cr0 & 0x80010000u) == 0x80010000u && !(cr4 & 0x10), "FAIL 4 KiB PG/WP without PSE");
    require((uintptr_t)kernel_test_run >= KERNEL_VIRTUAL_BASE, "FAIL higher-half execution");
    require(cr3 == (uintptr_t)&_paging_kernel_page_directory - KERNEL_VIRTUAL_BASE, "FAIL CR3 physical address");
    require(!_paging_kernel_page_directory.table[0].value, "FAIL identity mapping removed");
    require(!(_paging_kernel_page_directory.table[768].value & 4), "FAIL kernel supervisor protection");
    require(paging_statistics().memory_bytes <= 8u * 1024 * 1024, "FAIL detected small RAM");
    require(paging_allocate_check(0) && !paging_allocate_check(UINT32_MAX), "FAIL allocation byte rounding");
    require(!paging_user_buffer((void *)KERNEL_VIRTUAL_BASE, 1), "FAIL kernel pointer accepted");
    require(!paging_user_buffer((void *)0xBFFFFFFF, 2), "FAIL crossing pointer accepted");
    require(!paging_handle_page_fault(TEST_BASE, 0), "FAIL unallocated page treated as swap");
    require(paging_enable_swap(), "FAIL separate swap disk unavailable");
    uint32_t before = page_manager_state.free_page_frame_count;
    require(!paging_allocate_user_page_frame(&_paging_kernel_page_directory, (void *)(TEST_BASE + 1)), "FAIL unaligned allocation");
    for (uint32_t page = 0; page < TEST_PAGES; ++page) {
        volatile uint32_t *data = (void *)(TEST_BASE + page * PAGE_FRAME_SIZE);
        require(paging_allocate_user_page_frame(&_paging_kernel_page_directory, (void *)data), "FAIL user page allocation");
        for (uint32_t word = 0; word < 1024; ++word) data[word] = pattern(page, word, 0);
    }
    struct PageTable *table = paging_get_page_table(&_paging_kernel_page_directory, TEST_BASE >> 22);
    require(table != NULL && paging_get_page_table(NULL, 0) == NULL &&
            paging_get_page_table(&_paging_kernel_page_directory, 1023) == NULL, "FAIL page table lookup bounds");
    /* Remap the last (resident) allocated page to its own physical frame. */
    uint32_t last = TEST_BASE + (TEST_PAGES - 1) * PAGE_FRAME_SIZE;
    table = paging_get_page_table(&_paging_kernel_page_directory, last >> 22);
    uint32_t value = table->table[(last >> 12) & 1023].value;
    struct PageTableEntryFlag flags = {.present_bit = 1, .write_bit = 1, .us_bit = 1};
    update_page_directory_entry(&_paging_kernel_page_directory, (void *)(value & 0xFFFFF000), (void *)last, flags);
    require((table->table[(last >> 12) & 1023].value & 0xFFFFF007) == (value & 0xFFFFF007), "FAIL mapping helper flags/address");
    update_page_directory_entry(&_paging_kernel_page_directory, (void *)1, (void *)last, flags);
    require((table->table[(last >> 12) & 1023].value & 0xFFFFF007) == (value & 0xFFFFF007), "FAIL unaligned mapping accepted");
    require(!paging_allocate_user_page_frame(&_paging_kernel_page_directory, (void *)TEST_BASE), "FAIL duplicate allocation");
    require(paging_statistics().swap_outs > 0, "FAIL memory pressure did not swap");
    for (uint32_t round = 0; round < 2; ++round) {
        for (uint32_t n = 0; n < TEST_PAGES; ++n) {
            uint32_t page = round ? TEST_PAGES - n - 1 : n;
            volatile uint32_t *data = (void *)(TEST_BASE + page * PAGE_FRAME_SIZE);
            for (uint32_t word = 0; word < 1024; ++word) {
                require(data[word] == pattern(page, word, round), "FAIL swapped page exact contents");
                data[word] = pattern(page, word, round + 1);
            }
        }
    }
    require(paging_statistics().swap_ins > 0, "FAIL page fault did not swap in");
    require(!paging_handle_page_fault(TEST_BASE, 1), "FAIL protection fault resumed");
    paging_release_user_pages();
    require(page_manager_state.free_page_frame_count == before, "FAIL frame/page-table reclamation");
    require(!paging_statistics().resident_pages && !paging_statistics().swapped_pages, "FAIL page/slot cleanup");
    require(!paging_free_user_page_frame(&_paging_kernel_page_directory, (void *)TEST_BASE), "FAIL double free accepted");
    for (uint32_t i = 0; i < 4; ++i) {
        require(paging_allocate_user_page_frame(&_paging_kernel_page_directory, (void *)TEST_BASE), "FAIL repeated allocation");
        volatile uint32_t *data = (void *)TEST_BASE;
        for (uint32_t word = 0; word < 1024; ++word) require(data[word] == 0, "FAIL reused frame not zeroed");
        paging_release_user_pages();
        require(page_manager_state.free_page_frame_count == before, "FAIL repeated cleanup");
    }
    uint32_t directory_free_frames = page_manager_state.free_page_frame_count;
    struct PageDirectory *first = paging_create_new_page_directory();
    struct PageDirectory *second = paging_create_new_page_directory();
    require(first && second, "FAIL page directory allocation");
    require(first->table[0].value == 0 && first->table[768].value == _paging_kernel_page_directory.table[768].value,
            "FAIL new directory user/kernel mappings");
    for (uint32_t i = 768; i < RECURSIVE_PAGE_DIRECTORY_INDEX; ++i)
        require(first->table[i].value == _paging_kernel_page_directory.table[i].value,
                "FAIL copied kernel higher-half mapping");
    require((first->table[RECURSIVE_PAGE_DIRECTORY_INDEX].value & 0xFFFFF000) ==
            ((uintptr_t)first - KERNEL_VIRTUAL_BASE) &&
            (first->table[RECURSIVE_PAGE_DIRECTORY_INDEX].value & 7) == 3,
            "FAIL recursive page directory mapping");
    struct PageTable *first_table = paging_get_page_table(first, 2);
    struct PageTable *second_table = paging_get_page_table(second, 2);
    require(first_table && second_table && first_table != second_table &&
            (first->table[2].value & 0xFFFFF000) != (second->table[2].value & 0xFFFFF000) &&
            (first->table[2].value & 7) == 7, "FAIL address-space page-table isolation");
    require(!_paging_kernel_page_directory.table[2].value, "FAIL new address space modified kernel directory");
    struct PageDirectory *extra[PAGING_DIRECTORY_TABLE_MAX_COUNT - 3];
    for (uint32_t i = 0; i < PAGING_DIRECTORY_TABLE_MAX_COUNT - 3; ++i) {
        extra[i] = paging_create_new_page_directory();
        require(extra[i] != NULL, "FAIL page directory limit allocation");
    }
    require(paging_create_new_page_directory() == NULL, "FAIL page directory limit exceeded");
    for (uint32_t i = 0; i < PAGING_DIRECTORY_TABLE_MAX_COUNT - 3; ++i)
        require(paging_free_page_directory(extra[i]), "FAIL extra page directory reclamation");
    require(!paging_free_page_directory(NULL) &&
            !paging_free_page_directory(&_paging_kernel_page_directory),
            "FAIL invalid page directory freed");
    paging_use_page_directory(first);
    require(paging_get_current_page_directory_addr() == first, "FAIL page directory activation");
    require(!paging_free_page_directory(first), "FAIL active page directory freed");
    paging_use_page_directory(NULL);
    require(paging_get_current_page_directory_addr() == first, "FAIL invalid page directory activated");
    paging_use_page_directory(&_paging_kernel_page_directory);
    require(paging_get_current_page_directory_addr() == &_paging_kernel_page_directory,
            "FAIL return to kernel page directory");
    require(paging_free_page_directory(first) && paging_free_page_directory(second),
            "FAIL page directory reclamation");
    require(page_manager_state.free_page_frame_count == directory_free_frames,
            "FAIL page directory/page-table frame reclamation");
    log_line("PASS 4 KiB paging, swap, resource reuse and isolated page directories");
    finish(true);
}
