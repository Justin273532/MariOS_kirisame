#ifndef _SCHEDULER_H
#define _SCHEDULER_H

#include "header/process/process.h"

void scheduler_init(void);
void scheduler_handle_timer_interrupt(void);
uint32_t scheduler_get_timer_interrupt_count(void);
struct ProcessControlBlock *scheduler_select_next_process(void);
void scheduler_save_context_to_current_running_pcb(struct Context context);
__attribute__((noreturn)) void scheduler_switch_to_next_process(void);
__attribute__((noreturn)) void process_context_switch(struct Context context);

#endif
