#include "test_support.h"
#include "header/memory/paging.h"
#include "header/process/process.h"
#include "header/driver/cmos.h"

void kernel_test_run(void) {
    uint32_t free_before = page_manager_state.free_page_frame_count;
    struct PageDirectory *kernel_pd = paging_get_current_page_directory_addr();
    require(kernel_pd == &_paging_kernel_page_directory, "FAIL initial CR3 kernel PD");

    /* 1. Multi-Page-Directory creation and strict memory isolation at same VA. */
    struct PageDirectory *pd_a = paging_create_new_page_directory();
    struct PageDirectory *pd_b = paging_create_new_page_directory();
    require(pd_a != NULL && pd_b != NULL && pd_a != pd_b, "FAIL create two PDs");

    void *va = (void *)0x00400000u;
    require(paging_allocate_user_page_frame(pd_a, va), "FAIL alloc page in PD A");
    require(paging_allocate_user_page_frame(pd_b, va), "FAIL alloc page in PD B");

    paging_use_page_directory(pd_a);
    require(paging_get_current_page_directory_addr() == pd_a, "FAIL switch CR3 to PD A");
    *(volatile uint32_t *)va = 0x11223344u;

    paging_use_page_directory(pd_b);
    require(paging_get_current_page_directory_addr() == pd_b, "FAIL switch CR3 to PD B");
    require(*(volatile uint32_t *)va == 0u, "FAIL PD B saw PD A memory");
    *(volatile uint32_t *)va = 0xAABBCCDDu;

    paging_use_page_directory(pd_a);
    require(*(volatile uint32_t *)va == 0x11223344u, "FAIL PD A memory corrupted by PD B");

    /* 2. Demand-zero BSS reservation & fault-in inside isolated PD. */
    void *dz = (void *)0x00401000u;
    uint32_t free_before_dz = page_manager_state.free_page_frame_count;
    require(paging_reserve_user_demand_page(pd_a, dz), "FAIL reserve demand-zero page");
    require(page_manager_state.free_page_frame_count == free_before_dz,
            "FAIL demand-zero eagerly consumed physical frame");
    require(paging_user_buffer(dz, PAGE_FRAME_SIZE), "FAIL paging_user_buffer rejected demand-zero");
    /* Touching dz triggers #PF -> paging_handle_page_fault allocates zeroed frame. */
    require(*(volatile uint32_t *)dz == 0u, "FAIL demand-zero page not zeroed");
    *(volatile uint32_t *)dz = 0xDEADBEEFu;
    require(*(volatile uint32_t *)dz == 0xDEADBEEFu, "FAIL demand-zero page write");
    require(page_manager_state.free_page_frame_count + 1u == free_before_dz,
            "FAIL demand-zero did not allocate single physical frame");

    /* 3. Free both PDs and verify 100% frame reclamation (zero leaks). */
    require(paging_free_page_directory(pd_a), "FAIL free PD A");
    require(paging_get_current_page_directory_addr() == kernel_pd,
            "FAIL freeing active PD did not restore kernel PD");
    require(paging_free_page_directory(pd_b), "FAIL free PD B");
    require(!paging_free_page_directory(pd_b), "FAIL double free PD accepted");
    require(page_manager_state.free_page_frame_count == free_before,
            "FAIL PD frame/page-table reclamation leak");
    require(paging_statistics().resident_pages == 0u && paging_statistics().swapped_pages == 0u,
            "FAIL paging statistics not zero after PD free");

    /* 4. Process creation error paths on initialized empty filesystem. */
    initialize_filesystem_ext2();
    require(filesystem_ext2_is_ready(), "FAIL ext2 init in process test");
    struct EXT2DriverRequest bad_ep = {
        .buf = (void *)KERNEL_VIRTUAL_BASE, .name = "shell", .name_len = 5, .parent_inode = 1,
    };
    require(process_create_user_process(bad_ep) == PROCESS_CREATE_FAIL_INVALID_ENTRYPOINT,
            "FAIL kernel entrypoint not rejected");
    struct EXT2DriverRequest missing = {
        .buf = (void *)0, .name = "nonexistent", .name_len = 11, .parent_inode = 1,
    };
    require(process_create_user_process(missing) == PROCESS_CREATE_FAIL_FS_READ_FAILURE,
            "FAIL missing executable not rejected");
    require(page_manager_state.free_page_frame_count == free_before,
            "FAIL failed process creation leaked frames");
    require(process_get_active_count() == 0u, "FAIL failed process creation left active PCB");
    require(!process_destroy(999u), "FAIL destroying nonexistent PID succeeded");

    /* 5. CMOS RTC sanity check. */
    struct CMOSTime now = {0};
    cmos_read_time(&now);
    require(now.hour < 24u && now.minute < 60u && now.second < 60u &&
            now.month >= 1u && now.month <= 12u && now.day >= 1u && now.day <= 31u,
            "FAIL CMOS RTC fields out of valid range");

    log_line("PASS multi-PD isolation, demand-zero BSS, zero-leak reclamation, process validation, CMOS RTC");
    finish(true);
}
