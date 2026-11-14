#include "header/user/syscall.h"
#include "header/memory/paging.h"
#include "header/process/process.h"
#include "header/scheduler/scheduler.h"
#include "header/driver/framebuffer.h"
#include "header/driver/keyboard.h"
#include "header/driver/cmos.h"
#include "header/stdlib/string.h"

static struct ProcessControlBlock *process_find_by_pid(uint32_t pid) {
    for (uint32_t i = 0; i < PROCESS_COUNT_MAX; ++i) {
        struct ProcessControlBlock *pcb = process_get_process_slot(i);
        if (pcb && pcb->metadata.active && pcb->metadata.pid == pid) return pcb;
    }
    return NULL;
}

static uint32_t process_max_pid(void) {
    uint32_t max_pid = 0;
    for (uint32_t i = 0; i < PROCESS_COUNT_MAX; ++i) {
        struct ProcessControlBlock *pcb = process_get_process_slot(i);
        if (pcb && pcb->metadata.active && pcb->metadata.pid > max_pid) max_pid = pcb->metadata.pid;
    }
    return max_pid;
}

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
        case SYS_PUTCHAR_AT:
            framebuffer_write((uint8_t)(b >> 8), (uint8_t)b, (char)c, (uint8_t)d, 0);
            return 0;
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
        case SYS_CLOCK_GET_TIME: {
            if (!paging_user_buffer((void *)b, sizeof(struct UserClockTime))) return (uint32_t)-1;
            struct CMOSClockTime time;
            cmos_read_clock(&time);
            struct UserClockTime result = {time.hour, time.minute, time.second};
            memcpy((void *)b, &result, sizeof(result));
            return 0;
        }
        case SYS_EXEC: {
            struct EXT2DriverRequest request;
            char name[256];
            if (!user_request(b, &request, name)) return (uint32_t)-1;
            int32_t created = process_create_user_process(request);
            if (created != PROCESS_CREATE_SUCCESS) return (uint32_t)-1;
            uint32_t pid = process_max_pid();
            if (!pid) return (uint32_t)-1;
            if (!process_get_current_running_pcb_pointer() &&
                !process_execute_first_ready_user_process())
                return (uint32_t)-1;
            return pid;
        }
        case SYS_PS: {
            if (c == 0 || !paging_user_buffer((void *)b, c * sizeof(struct ProcessInfo)))
                return (uint32_t)-1;
            uint32_t written = 0;
            for (uint32_t i = 0; i < PROCESS_COUNT_MAX && written < c; ++i) {
                struct ProcessControlBlock *pcb = process_get_process_slot(i);
                if (!pcb || !pcb->metadata.active) continue;
                struct ProcessInfo info = {
                    .pid = pcb->metadata.pid,
                    .state = (uint32_t)pcb->metadata.state,
                    .name = {0}
                };
                uint32_t name_length = 0;
                while (name_length < PROCESS_INFO_NAME_LENGTH - 1 &&
                       pcb->metadata.process_name[name_length]) {
                    info.name[name_length] = pcb->metadata.process_name[name_length];
                    ++name_length;
                }
                info.name[name_length] = 0;
                memcpy((void *)((uintptr_t)b + written * sizeof(info)), &info, sizeof(info));
                ++written;
            }
            return written;
        }
        case SYS_KILL: {
            uint32_t pid = (uint32_t)b;
            struct ProcessControlBlock *target = process_find_by_pid(pid);
            if (!target) return (uint32_t)-1;
            if (target == process_get_current_running_pcb_pointer()) return (uint32_t)-1;
            if (!process_destroy(pid)) return (uint32_t)-1;
            return 0;
        }
        case SYS_EXIT: {
            struct ProcessControlBlock *current = process_get_current_running_pcb_pointer();
            if (!current) return 0;
            if (!process_set_current_running_pcb_pointer(NULL)) return (uint32_t)-1;
            paging_use_page_directory(&_paging_kernel_page_directory);
            if (!process_destroy(current->metadata.pid)) {
                for (;;) __asm__ volatile("cli; hlt");
            }
            struct ProcessControlBlock *next = scheduler_select_next_process();
            if (!next) for (;;) __asm__ volatile("cli; hlt");
            if (!process_set_current_running_pcb_pointer(next))
                for (;;) __asm__ volatile("cli; hlt");
            paging_use_page_directory(next->context.page_directory_virtual_addr);
            process_context_switch(next->context);
        }
        default: return (uint32_t)-1;
    }
}
