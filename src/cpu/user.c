#include "header/user/syscall.h"
#include "header/memory/paging.h"

extern void kernel_execute_user_program(uint32_t entry, uint32_t stack) __attribute__((noreturn));
_Static_assert(USER_IMAGE_LIMIT % PAGE_FRAME_SIZE == 0, "user window is page aligned");
_Static_assert(USER_IMAGE_LIMIT / PAGE_FRAME_SIZE + USER_STACK_PAGES <= PAGING_MAX_USER_PAGES,
               "user image and stack fit the page bookkeeping capacity");
bool user_launch_shell(void) {
    struct EXT2DriverRequest request = {.name = "shell", .name_len = 5, .parent_inode = 1};
    struct EXT2DirectoryItem info;
    if (ext2_lookup(request, &info) != 0 || info.file_type != EXT2_FT_REG_FILE ||
        info.size == 0 || info.size > USER_FILE_MAX_SIZE) return false;
    (void)paging_enable_swap();
    /* Flat bytes load at the entry address. Map and zero the
     * complete fixed window, including BSS absent from the file, in 4 KiB pages.
     * The shell's three buffers need about 12 MiB, not eight 4 KiB frames. */
    for (uint32_t offset = 0; offset < USER_IMAGE_LIMIT; offset += PAGE_FRAME_SIZE)
        if (!paging_allocate_user_page_frame(&_paging_kernel_page_directory,
                                              (void *)(USER_IMAGE_BASE + offset))) goto failed;
    request.buf = (void *)USER_IMAGE_BASE;
    request.buffer_size = info.size;
    if (read(request) != 0) goto failed;
    for (uint32_t i = 1; i <= USER_STACK_PAGES; ++i)
        if (!paging_allocate_user_page_frame(&_paging_kernel_page_directory,
                                              (void *)(USER_STACK_TOP - i * PAGE_FRAME_SIZE))) goto failed;
    kernel_execute_user_program(USER_IMAGE_BASE, USER_STACK_TOP);
failed:
    paging_release_user_pages();
    return false;
}
