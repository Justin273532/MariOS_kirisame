#include "header/process/process.h"
#include "header/cpu/gdt.h"
#include "header/memory/paging.h"
#include "header/stdlib/string.h"
#include "header/user/syscall.h"

static struct ProcessControlBlock _process_list[PROCESS_COUNT_MAX];
static struct ProcessControlBlock *current_running_process;
static uint32_t next_process_pid = 1;

extern void kernel_execute_user_program(uint32_t entry, uint32_t stack)
    __attribute__((noreturn));

static uint32_t page_count(uint32_t size) {
    return size / PAGE_FRAME_SIZE + (size % PAGE_FRAME_SIZE != 0);
}

static bool allocate_process_page(struct ProcessControlBlock *pcb, uint32_t address) {
    if (pcb->memory.page_frame_used_count >= PROCESS_PAGE_FRAME_COUNT_MAX) return false;
    if (!paging_allocate_user_page_frame(pcb->context.page_directory_virtual_addr,
                                         (void *)(uintptr_t)address)) return false;
    pcb->memory.virtual_addr_used[pcb->memory.page_frame_used_count++] =
        (void *)(uintptr_t)address;
    return true;
}

static bool allocate_process_range(struct ProcessControlBlock *pcb, uint32_t start,
                                   uint32_t end) {
    for (uint32_t address = start; address < end; address += PAGE_FRAME_SIZE)
        if (!allocate_process_page(pcb, address)) return false;
    return true;
}

static uint32_t generate_pid(void) {
    for (;;) {
        uint32_t candidate = next_process_pid++;
        if (!candidate) continue;
        bool used = false;
        for (uint32_t i = 0; i < PROCESS_COUNT_MAX; ++i)
            if (_process_list[i].metadata.active && _process_list[i].metadata.pid == candidate) {
                used = true;
                break;
            }
        if (!used) return candidate;
    }
}

static int32_t creation_failure(struct ProcessControlBlock *pcb,
                                struct PageDirectory *original_directory,
                                int32_t result) {
    if (paging_get_current_page_directory_addr() != original_directory)
        paging_use_page_directory(original_directory);
    if (pcb->context.page_directory_virtual_addr &&
        !paging_free_page_directory(pcb->context.page_directory_virtual_addr)) {
        pcb->metadata.pid = generate_pid();
        pcb->metadata.state = PROCESS_STATE_BLOCKED;
        pcb->metadata.active = true;
        return PROCESS_CREATE_FAIL_CLEANUP_FAILURE;
    }
    memset(pcb, 0, sizeof(*pcb));
    return result;
}

struct ProcessControlBlock *process_get_current_running_pcb_pointer(void) {
    return current_running_process;
}

struct ProcessControlBlock *process_get_process_slot(uint32_t index) {
    return index < PROCESS_COUNT_MAX ? &_process_list[index] : NULL;
}

bool process_set_current_running_pcb_pointer(struct ProcessControlBlock *pcb) {
    if (pcb) {
        uint32_t index = 0;
        while (index < PROCESS_COUNT_MAX && &_process_list[index] != pcb) ++index;
        if (index == PROCESS_COUNT_MAX || !pcb->metadata.active ||
            (pcb->metadata.state != PROCESS_STATE_READY &&
             pcb->metadata.state != PROCESS_STATE_RUNNING))
            return false;
    }
    if (current_running_process && current_running_process != pcb)
        current_running_process->metadata.state = PROCESS_STATE_READY;
    current_running_process = pcb;
    if (pcb) pcb->metadata.state = PROCESS_STATE_RUNNING;
    return true;
}

bool process_execute_first_ready_user_process(void) {
    if (current_running_process) return false;
    for (uint32_t i = 0; i < PROCESS_COUNT_MAX; ++i) {
        struct ProcessControlBlock *pcb = &_process_list[i];
        if (!pcb->metadata.active || pcb->metadata.state != PROCESS_STATE_READY)
            continue;
        if (!process_set_current_running_pcb_pointer(pcb)) return false;
        paging_use_page_directory(pcb->context.page_directory_virtual_addr);
        if (paging_get_current_page_directory_addr() !=
            pcb->context.page_directory_virtual_addr) {
            (void)process_set_current_running_pcb_pointer(NULL);
            return false;
        }
        kernel_execute_user_program(pcb->context.eip, pcb->context.cpu.stack.esp);
    }
    return false;
}

int32_t process_create_user_process(struct EXT2DriverRequest request) {
    uint32_t pcb_index = 0;
    while (pcb_index < PROCESS_COUNT_MAX &&
           (_process_list[pcb_index].metadata.active ||
            _process_list[pcb_index].context.page_directory_virtual_addr))
        ++pcb_index;
    if (pcb_index == PROCESS_COUNT_MAX) return PROCESS_CREATE_FAIL_MAX_PROCESS_EXCEEDED;
    if (!request.name || !request.name_len) return PROCESS_CREATE_FAIL_FS_READ_FAILURE;

    struct EXT2DirectoryItem info;
    if (ext2_lookup(request, &info) != 0 || info.file_type != EXT2_FT_REG_FILE)
        return PROCESS_CREATE_FAIL_FS_READ_FAILURE;
    if (info.size < sizeof(struct UserImageHeader) || info.size > USER_IMAGE_LIMIT)
        return PROCESS_CREATE_FAIL_INVALID_ENTRYPOINT;

    uint32_t file_end = page_count(info.size) * PAGE_FRAME_SIZE;
    if (page_count(info.size) + 1 > PROCESS_PAGE_FRAME_COUNT_MAX)
        return PROCESS_CREATE_FAIL_NOT_ENOUGH_MEMORY;

    struct ProcessControlBlock *pcb = &_process_list[pcb_index];
    memset(pcb, 0, sizeof(*pcb));
    pcb->context.page_directory_virtual_addr = paging_create_new_page_directory();
    if (!pcb->context.page_directory_virtual_addr)
        return creation_failure(pcb, paging_get_current_page_directory_addr(),
                                PROCESS_CREATE_FAIL_NOT_ENOUGH_MEMORY);
    if (!allocate_process_range(pcb, USER_IMAGE_BASE, USER_IMAGE_BASE + file_end))
        return creation_failure(pcb, paging_get_current_page_directory_addr(),
                                PROCESS_CREATE_FAIL_NOT_ENOUGH_MEMORY);

    struct PageDirectory *original_directory = paging_get_current_page_directory_addr();
    paging_use_page_directory(pcb->context.page_directory_virtual_addr);
    request.buf = (void *)(uintptr_t)USER_IMAGE_BASE;
    request.buffer_size = info.size;
    request.is_directory = false;
    if (read(request) != 0)
        return creation_failure(pcb, original_directory, PROCESS_CREATE_FAIL_FS_READ_FAILURE);

    struct UserImageHeader image;
    memcpy(&image, (void *)(uintptr_t)USER_IMAGE_BASE, sizeof(image));
    if (image.magic != USER_IMAGE_MAGIC || image.file_size != info.size ||
        image.memory_size < image.file_size || image.memory_size > USER_IMAGE_LIMIT ||
        image.entry < USER_IMAGE_BASE + sizeof(image) ||
        image.entry >= USER_IMAGE_BASE + image.file_size)
        return creation_failure(pcb, original_directory, PROCESS_CREATE_FAIL_INVALID_ENTRYPOINT);

    uint32_t memory_end = page_count(image.memory_size) * PAGE_FRAME_SIZE;
    if (page_count(image.memory_size) + 1 > PROCESS_PAGE_FRAME_COUNT_MAX)
        return creation_failure(pcb, original_directory, PROCESS_CREATE_FAIL_NOT_ENOUGH_MEMORY);
    if (!allocate_process_range(pcb, USER_IMAGE_BASE + file_end,
                                USER_IMAGE_BASE + memory_end) ||
        !allocate_process_range(pcb, USER_STACK_TOP - USER_STACK_PAGES * PAGE_FRAME_SIZE,
                                USER_STACK_TOP))
        return creation_failure(pcb, original_directory, PROCESS_CREATE_FAIL_NOT_ENOUGH_MEMORY);

    paging_use_page_directory(original_directory);
    pcb->context.eip = image.entry;
    pcb->context.eflags = CPU_EFLAGS_BASE_FLAG | CPU_EFLAGS_FLAG_INTERRUPT_ENABLE;
    pcb->context.cs = GDT_USER_CODE_SEGMENT_SELECTOR | 3;
    pcb->context.ss = GDT_USER_DATA_SEGMENT_SELECTOR | 3;
    pcb->context.cpu.stack.esp = USER_STACK_TOP;
    pcb->context.cpu.segment.ds = pcb->context.ss;
    pcb->context.cpu.segment.es = pcb->context.ss;
    pcb->context.cpu.segment.fs = pcb->context.ss;
    pcb->context.cpu.segment.gs = pcb->context.ss;
    pcb->metadata.pid = generate_pid();
    pcb->metadata.state = PROCESS_STATE_READY;
    pcb->metadata.active = true;
    uint32_t name_length = request.name_len;
    if (name_length >= PROCESS_NAME_LENGTH_MAX) name_length = PROCESS_NAME_LENGTH_MAX - 1;
    memcpy(pcb->metadata.process_name, request.name, name_length);
    pcb->metadata.process_name[name_length] = '\0';
    return PROCESS_CREATE_SUCCESS;
}

bool process_destroy(uint32_t pid) {
    for (uint32_t i = 0; i < PROCESS_COUNT_MAX; ++i) {
        struct ProcessControlBlock *pcb = &_process_list[i];
        if (!pcb->metadata.active || pcb->metadata.pid != pid) continue;
        if (pcb == current_running_process ||
            pcb->context.page_directory_virtual_addr == paging_get_current_page_directory_addr())
            return false;
        if (!paging_free_page_directory(pcb->context.page_directory_virtual_addr)) return false;
        memset(pcb, 0, sizeof(*pcb));
        return true;
    }
    return false;
}
