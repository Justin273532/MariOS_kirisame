#ifndef _PROCESS_H
#define _PROCESS_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

#include "header/cpu/interrupt.h"
#include "header/memory/paging.h"
#include "header/filesystem/marifs.h"

#define PROCESS_NAME_LENGTH_MAX 32u
#define PROCESS_COUNT_MAX       16u

#define CPU_EFLAGS_BASE_FLAG               0x2u
#define CPU_EFLAGS_FLAG_INTERRUPT_ENABLE   0x200u

/* Return code constants for process_create_user_process() */
#define PROCESS_CREATE_SUCCESS                   0
#define PROCESS_CREATE_FAIL_MAX_PROCESS_EXCEEDED 1
#define PROCESS_CREATE_FAIL_INVALID_ENTRYPOINT   2
#define PROCESS_CREATE_FAIL_NOT_ENOUGH_MEMORY    3
#define PROCESS_CREATE_FAIL_FS_READ_FAILURE      4

typedef enum PROCESS_STATE {
    PROCESS_STATE_INACTIVE = 0,
    PROCESS_STATE_READY    = 1,
    PROCESS_STATE_RUNNING  = 2,
    PROCESS_STATE_BLOCKED  = 3,
    PROCESS_STATE_ZOMBIE   = 4,
} PROCESS_STATE;

/* Dynamic Process Size (3 pts): linked list of tracked virtual pages (no static cap!) */
struct ProcessPageNode {
    void                   *vaddr;
    struct ProcessPageNode *next;
};

struct Context {
    struct CPURegister    cpu;
    uint32_t              eip;
    uint32_t              eflags;
    struct PageDirectory *page_directory_virtual_addr;
} __attribute__((packed));

struct ProcessControlBlock {
    struct {
        uint32_t      pid;
        uint32_t      parent_pid;
        char          name[PROCESS_NAME_LENGTH_MAX];
        PROCESS_STATE state;
        int32_t       exit_code;
        uint32_t      waiting_on_pid;
        uint32_t      cwd_inode;
        bool          waitable;
    } metadata;

    struct Context context;

    struct {
        struct ProcessPageNode *page_list_head;
        uint32_t                page_frame_used_count;
        uint32_t                heap_start;
        uint32_t                heap_break;
    } memory;

    /* Kernel-managed pipe buffers for separate /bin command pipelines */
    struct {
        uint8_t *stdin_buf;
        uint32_t stdin_len;
        uint32_t stdin_pos;
        uint8_t *stdout_buf;
        uint32_t stdout_cap;
        uint32_t stdout_len;
        bool     capture_stdout;
    } io;
};

struct ProcessManagerState {
    uint32_t active_process_count;
    uint32_t next_pid;
};

extern struct ProcessControlBlock _process_list[PROCESS_COUNT_MAX];
extern struct ProcessManagerState process_manager_state;

struct ProcessControlBlock *process_get_current_running_pcb_pointer(void);
struct ProcessControlBlock *process_find_by_pid(uint32_t pid);

int32_t process_create_user_process(struct MariFSRequest request);
int32_t process_create_user_process_ex(struct MariFSRequest request,
                                       uint32_t argc, const char *const *argv,
                                       uint32_t cwd_inode,
                                       const void *stdin_data, uint32_t stdin_len,
                                       bool capture_stdout,
                                       uint32_t *out_pid);

bool    process_destroy(uint32_t pid);
void    process_exit_current(int32_t exit_code);
int32_t process_reap_zombie(uint32_t child_pid, int32_t *out_status,
                            void *stdout_dst, uint32_t stdout_cap, uint32_t *stdout_len_out);
void   *process_sbrk(struct ProcessControlBlock *pcb, int32_t increment);
uint32_t process_get_active_count(void);
void    process_stdout_write(struct ProcessControlBlock *pcb, const char *data, uint32_t len);

#endif
