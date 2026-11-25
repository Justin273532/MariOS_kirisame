#include "header/user/syscall.h"
#include "header/memory/paging.h"
#include "header/process/process.h"
#include "header/scheduler/scheduler.h"

/*
 * Transitions the system from kernel initialization into interactive user space.
 * Enables disk swap when a swap drive is attached, spawns the initial `/shell`
 * Ring-3 process from MariFS, starts the preemptive PIT scheduler, and performs
 * the first context switch into user mode (never returning on success).
 */
bool user_launch_shell(void) {
    (void)paging_enable_swap();
    struct MariFSRequest request = {
        .buf = (void *)0,
        .name = "shell",
        .name_len = 5,
        .parent_inode = MARIFS_ROOT_ID,
        .buffer_size = 0x100000u,
        .is_directory = false,
    };
    const char *argv[1] = { "shell" };
    if (process_create_user_process_ex(request, 1, argv, MARIFS_ROOT_ID, NULL, 0, false, NULL) != PROCESS_CREATE_SUCCESS)
        return false;
    scheduler_init();
    scheduler_switch_to_next_process();
}
