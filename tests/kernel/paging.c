#include "test_support.h"
#include "header/memory/paging.h"
#define TEST_PAGES 1536u
#define TEST_BASE 0x10000000u
static struct PageDirectory alternate_directory;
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
    require(paging_get_current_page_directory_addr() == &_paging_kernel_page_directory,
            "FAIL current directory does not match CR3");
    memcpy(&alternate_directory, &_paging_kernel_page_directory, sizeof(alternate_directory));
    uint32_t alternate_physical = (uintptr_t)&alternate_directory - KERNEL_VIRTUAL_BASE;
    alternate_directory.table[1023].value = alternate_physical | 3;
    uint32_t free_before_switch = page_manager_state.free_page_frame_count;
    __asm__ volatile("mov %0, %%cr3" : : "r"(alternate_physical) : "memory");
    require(paging_get_current_page_directory_addr() == &alternate_directory,
            "FAIL current directory is hardcoded instead of reading active CR3");
    require(paging_get_page_table(&alternate_directory, 0) == NULL &&
            paging_get_page_table(&_paging_kernel_page_directory, 0) == NULL,
            "FAIL M3 mapping mixes foreign address-space state");
    require(!paging_allocate_user_page_frame(&_paging_kernel_page_directory, (void *)TEST_BASE),
            "FAIL allocation accepted under foreign CR3");
    require(!paging_free_user_page_frame(&_paging_kernel_page_directory, (void *)TEST_BASE),
            "FAIL free accepted under foreign CR3");
    paging_release_user_pages();
    require(page_manager_state.free_page_frame_count == free_before_switch,
            "FAIL foreign CR3 changed frame bookkeeping");
    __asm__ volatile("mov %0, %%cr3" : : "r"(cr3) : "memory");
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
    log_line("PASS 4 KiB higher-half paging, detected RAM, swap faults/exact bytes, resource reuse");
    finish(true);
}
