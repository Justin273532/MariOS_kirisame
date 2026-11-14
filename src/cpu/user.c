#include "header/process/process.h"
#include "header/user/syscall.h"
#include "header/memory/paging.h"

bool user_launch_shell(void) {
    struct EXT2DriverRequest request = {.name = "shell", .name_len = 5, .parent_inode = 1};
    (void)paging_enable_swap();
    if (process_create_user_process(request) != PROCESS_CREATE_SUCCESS) return false;
    return process_execute_first_ready_user_process();
}
