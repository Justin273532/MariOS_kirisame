#include "header/scheduler/scheduler.h"
#include "header/cpu/interrupt.h"
#include "header/memory/paging.h"
#include <stddef.h>

_Static_assert(offsetof(struct Context, cpu.index.edi) == 0, "Context.edi offset");
_Static_assert(offsetof(struct Context, cpu.index.esi) == 4, "Context.esi offset");
_Static_assert(offsetof(struct Context, cpu.stack.ebp) == 8, "Context.ebp offset");
_Static_assert(offsetof(struct Context, cpu.stack.esp) == 12, "Context.esp offset");
_Static_assert(offsetof(struct Context, cpu.general.ebx) == 16, "Context.ebx offset");
_Static_assert(offsetof(struct Context, cpu.general.edx) == 20, "Context.edx offset");
_Static_assert(offsetof(struct Context, cpu.general.ecx) == 24, "Context.ecx offset");
_Static_assert(offsetof(struct Context, cpu.general.eax) == 28, "Context.eax offset");
_Static_assert(offsetof(struct Context, cpu.segment.gs) == 32, "Context.gs offset");
_Static_assert(offsetof(struct Context, cpu.segment.fs) == 36, "Context.fs offset");
_Static_assert(offsetof(struct Context, cpu.segment.es) == 40, "Context.es offset");
_Static_assert(offsetof(struct Context, cpu.segment.ds) == 44, "Context.ds offset");
_Static_assert(offsetof(struct Context, eip) == 48, "Context.eip offset");
_Static_assert(offsetof(struct Context, eflags) == 52, "Context.eflags offset");
_Static_assert(offsetof(struct Context, page_directory_virtual_addr) == 56, "Context.pd offset");

static int32_t current_process_index = -1;

void scheduler_init(void) {
    current_process_index = -1;
    activate_timer_interrupt();
}

void scheduler_save_context_to_current_running_pcb(struct Context ctx) {
    struct ProcessControlBlock *current = process_get_current_running_pcb_pointer();
    if (current != NULL) {
        current->context = ctx;
    }
}

/*
 * scheduler_switch_to_next_process: Preemptive Round-Robin dispatcher.
 * Demotes the currently RUNNING process back to READY, scans `_process_list`
 * circularly for the next READY process, switches CR3 to its PageDirectory,
 * and transfers control via `process_context_switch()` (never returns).
 * If all processes are BLOCKED waiting on IRQs/children, halts CPU until an IRQ fires.
 */
__attribute__((noreturn)) void scheduler_switch_to_next_process(void) {
    if (current_process_index >= 0 &&
        current_process_index < (int32_t)PROCESS_COUNT_MAX &&
        _process_list[current_process_index].metadata.state == PROCESS_STATE_RUNNING) {
        _process_list[current_process_index].metadata.state = PROCESS_STATE_READY;
    }

    for (;;) {
        int32_t start = (current_process_index + 1) % (int32_t)PROCESS_COUNT_MAX;
        int32_t chosen = -1;
        bool has_blocked = false;
        for (uint32_t step = 0; step < PROCESS_COUNT_MAX; ++step) {
            int32_t idx = (start + (int32_t)step) % (int32_t)PROCESS_COUNT_MAX;
            if (_process_list[idx].metadata.state == PROCESS_STATE_READY) {
                chosen = idx;
                break;
            }
            if (_process_list[idx].metadata.state == PROCESS_STATE_BLOCKED)
                has_blocked = true;
        }

        if (chosen >= 0) {
            current_process_index = chosen;
            struct ProcessControlBlock *next = &_process_list[chosen];
            next->metadata.state = PROCESS_STATE_RUNNING;
            paging_use_page_directory(next->context.page_directory_virtual_addr);
            process_context_switch(next->context);
        }

        /* If some processes are blocked waiting on IRQs/children, sleep cleanly until next IRQ! */
        current_process_index = -1;
        paging_use_page_directory(&_paging_kernel_page_directory);
        if (!has_blocked) {
            for (;;) __asm__ volatile("cli; hlt");
        }
        __asm__ volatile("sti; hlt; cli" : : : "memory");
    }
}
