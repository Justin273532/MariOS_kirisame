#ifndef _SCHEDULER_H
#define _SCHEDULER_H

#include "header/process/process.h"

/**
 * Load all general-purpose & segment registers from ctx and resume execution
 * in Ring 3 via IRET. Implemented in src/cpu/context-switch.s.
 */
__attribute__((noreturn)) extern void process_context_switch(struct Context ctx);

/**
 * Initialize scheduler and activate PIT IRQ0 timer interrupt.
 */
void scheduler_init(void);

/**
 * Save interrupted CPU context into the currently running process's PCB.
 */
void scheduler_save_context_to_current_running_pcb(struct Context ctx);

/**
 * Select the next runnable process using Round Robin and perform context switch.
 */
__attribute__((noreturn)) void scheduler_switch_to_next_process(void);

#endif
