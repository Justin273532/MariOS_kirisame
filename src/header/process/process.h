#ifndef _PROCESS_H
#define _PROCESS_H

#include <stdbool.h>
#include <stdint.h>

#include "header/cpu/interrupt.h"
#include "header/memory/paging.h"
#include "header/user/syscall.h"

#define PROCESS_NAME_LENGTH_MAX 32u
#define PROCESS_PAGE_FRAME_COUNT_MAX \
    (USER_IMAGE_LIMIT / PAGE_FRAME_SIZE + USER_STACK_PAGES)
#define PROCESS_COUNT_MAX 16u

#define PROCESS_CREATE_SUCCESS 0
#define PROCESS_CREATE_FAIL_MAX_PROCESS_EXCEEDED 1
#define PROCESS_CREATE_FAIL_INVALID_ENTRYPOINT 2
#define PROCESS_CREATE_FAIL_NOT_ENOUGH_MEMORY 3
#define PROCESS_CREATE_FAIL_FS_READ_FAILURE 4
#define PROCESS_CREATE_FAIL_CLEANUP_FAILURE 5

#define CPU_EFLAGS_BASE_FLAG 0x2u
#define CPU_EFLAGS_FLAG_CARRY 0x1u
#define CPU_EFLAGS_FLAG_PARITY 0x4u
#define CPU_EFLAGS_FLAG_AUX_CARRY 0x10u
#define CPU_EFLAGS_FLAG_ZERO 0x40u
#define CPU_EFLAGS_FLAG_SIGN 0x80u
#define CPU_EFLAGS_FLAG_TRAP 0x100u
#define CPU_EFLAGS_FLAG_INTERRUPT_ENABLE 0x200u
#define CPU_EFLAGS_FLAG_DIRECTION 0x400u
#define CPU_EFLAGS_FLAG_OVERFLOW 0x800u
#define CPU_EFLAGS_FLAG_IO_PRIVILEGE 0x3000u
#define CPU_EFLAGS_FLAG_NESTED_TASK 0x4000u
#define CPU_EFLAGS_FLAG_MODE 0x8000u
#define CPU_EFLAGS_FLAG_RESUME 0x10000u
#define CPU_EFLAGS_FLAG_VIRTUAL_8086 0x20000u
#define CPU_EFLAGS_FLAG_ALIGNMENT_CHECK 0x40000u
#define CPU_EFLAGS_FLAG_VINTERRUPT_FLAG 0x80000u
#define CPU_EFLAGS_FLAG_VINTERRUPT_PENDING 0x100000u
#define CPU_EFLAGS_FLAG_CPUID_INSTRUCTION 0x200000u
#define CPU_EFLAGS_FLAG_AES_SCHEDULE_LOAD 0x40000000u
#define CPU_EFLAGS_FLAG_ALTER_INSTRUCTION 0x80000000u

typedef enum PROCESS_STATE {
    PROCESS_STATE_READY,
    PROCESS_STATE_RUNNING,
    PROCESS_STATE_BLOCKED
} PROCESS_STATE;

struct Context {
    struct CPURegister cpu;
    uint32_t eip;
    uint32_t eflags;
    uint32_t cs;
    uint32_t ss;
    struct PageDirectory *page_directory_virtual_addr;
};

struct ProcessControlBlock {
    struct {
        uint32_t pid;
        char process_name[PROCESS_NAME_LENGTH_MAX];
        PROCESS_STATE state;
        bool active;
    } metadata;
    struct Context context;
    struct {
        void *virtual_addr_used[PROCESS_PAGE_FRAME_COUNT_MAX];
        uint32_t page_frame_used_count;
    } memory;
};

struct ProcessControlBlock *process_get_current_running_pcb_pointer(void);
struct ProcessControlBlock *process_get_process_slot(uint32_t index);
bool process_set_current_running_pcb_pointer(struct ProcessControlBlock *pcb);
int32_t process_create_user_process(struct EXT2DriverRequest request);
bool process_execute_first_ready_user_process(void);
bool process_destroy(uint32_t pid);

#endif
