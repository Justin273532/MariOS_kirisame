#include "header/user/syscall.h"
#include "header/memory/paging.h"
#include "header/stdlib/string.h"

extern void kernel_execute_user_program(uint32_t entry, uint32_t stack) __attribute__((noreturn));
bool user_launch_shell(void) {
    struct EXT2DriverRequest request = {.name = "shell", .name_len = 5, .parent_inode = 1};
    struct EXT2DirectoryItem info;
    if (ext2_lookup(request, &info) != 0 || info.file_type != EXT2_FT_REG_FILE ||
        info.size < sizeof(struct UserImageHeader) || info.size > 0x100000) return false;
    (void)paging_enable_swap();
    uint32_t loaded = (info.size + PAGE_FRAME_SIZE - 1) & ~(PAGE_FRAME_SIZE - 1);
    for (uint32_t offset = 0; offset < loaded; offset += PAGE_FRAME_SIZE)
        if (!paging_allocate_user_page_frame(&_paging_kernel_page_directory,
                                              (void *)(USER_IMAGE_BASE + offset))) goto failed;
    request.buf = (void *)USER_IMAGE_BASE;
    request.buffer_size = info.size;
    if (read(request) != 0) goto failed;
    struct UserImageHeader header;
    memcpy(&header, (void *)USER_IMAGE_BASE, sizeof(header));
    if (header.magic != USER_IMAGE_MAGIC || header.file_size != info.size ||
        header.memory_size < info.size || header.memory_size > USER_IMAGE_LIMIT ||
        header.entry < USER_IMAGE_BASE + sizeof(header) || header.entry >= USER_IMAGE_BASE + info.size) goto failed;
    for (uint32_t offset = loaded; offset < header.memory_size; offset += PAGE_FRAME_SIZE)
        if (!paging_allocate_user_page_frame(&_paging_kernel_page_directory,
                                              (void *)(USER_IMAGE_BASE + offset))) goto failed;
    for (uint32_t i = 1; i <= USER_STACK_PAGES; ++i)
        if (!paging_allocate_user_page_frame(&_paging_kernel_page_directory,
                                              (void *)(USER_STACK_TOP - i * PAGE_FRAME_SIZE))) goto failed;
    kernel_execute_user_program(header.entry, USER_STACK_TOP);
failed:
    paging_release_user_pages();
    return false;
}
