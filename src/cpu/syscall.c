#include "header/user/syscall.h"
#include "header/memory/paging.h"
#include "header/driver/framebuffer.h"
#include "header/driver/keyboard.h"
#include "header/stdlib/string.h"

static bool user_request(uint32_t address, struct EXT2DriverRequest *request, char name[256]) {
    if (!paging_user_buffer((void *)address, sizeof(*request))) return false;
    memcpy(request, (void *)address, sizeof(*request));
    if (!request->name_len || !paging_user_buffer(request->name, request->name_len)) return false;
    memcpy(name, request->name, request->name_len);
    name[request->name_len] = 0;
    request->name = name;
    return true;
}
uint32_t syscall_dispatch(uint32_t service, uint32_t b, uint32_t c, uint32_t d) {
    struct EXT2DriverRequest request;
    char name[256];
    if (service <= SYS_DELETE) {
        if (!user_request(b, &request, name) ||
            (c && !paging_user_buffer((void *)c, sizeof(int8_t)))) return (uint32_t)-1;
        uint32_t bytes = service == SYS_READ_DIRECTORY ? sizeof(struct EXT2Inode) : request.buffer_size;
        bool buffer_needed = service == SYS_READ || service == SYS_READ_DIRECTORY ||
            (service == SYS_WRITE && !request.is_directory);
        if (buffer_needed && (bytes > DISK_SPACE || !paging_user_buffer(request.buf, bytes))) return (uint32_t)-1;
        int8_t result;
        if (service == SYS_READ) result = read(request);
        else if (service == SYS_READ_DIRECTORY) result = read_directory(&request);
        else if (service == SYS_WRITE) result = write(&request);
        else result = delete(request);
        if (c) *(int8_t *)c = result;
        return (uint32_t)(int32_t)result;
    }
    switch (service) {
        case SYS_GETCHAR: {
            if (!paging_user_buffer((void *)b, 1)) return (uint32_t)-1;
            struct KeyboardEvent event;
            char ch = 0;
            while (keyboard_read_event(&event)) {
                if (event.pressed && event.has_character) { ch = (char)event.character; break; }
            }
            *(char *)b = ch;
            return (uint8_t)ch;
        }
        case SYS_PUTCHAR: framebuffer_putc((char)b, (uint8_t)c); return 0;
        case SYS_PUTS:
            if (c > DISK_SPACE || !paging_user_buffer((void *)b, c)) return (uint32_t)-1;
            for (uint32_t i = 0; i < c; ++i) framebuffer_putc(((const char *)b)[i], (uint8_t)d);
            return 0;
        case SYS_KEYBOARD_ACTIVATE: keyboard_state_activate(); return 0;
        case SYS_LIST:
            if (!paging_user_buffer((void *)d, sizeof(struct EXT2DirectoryItem))) return (uint32_t)-1;
            return (uint32_t)(int32_t)ext2_list(b, c, (void *)d);
        case SYS_LOOKUP:
            if (!user_request(b, &request, name) ||
                !paging_user_buffer((void *)c, sizeof(struct EXT2DirectoryItem))) return (uint32_t)-1;
            return (uint32_t)(int32_t)ext2_lookup(request, (void *)c);
        case SYS_MOVE: {
            struct EXT2DriverRequest destination;
            char destination_name[256];
            if (!user_request(b, &request, name) || !user_request(c, &destination, destination_name)) return (uint32_t)-1;
            return (uint32_t)(int32_t)ext2_move(request, destination.parent_inode,
                                               destination.name, destination.name_len);
        }
        case SYS_MEMORY_STATS: {
            if (!paging_user_buffer((void *)b, sizeof(struct PagingStatistics))) return (uint32_t)-1;
            struct PagingStatistics value = paging_statistics();
            memcpy((void *)b, &value, sizeof(value));
            return 0;
        }
        default: return (uint32_t)-1;
    }
}
