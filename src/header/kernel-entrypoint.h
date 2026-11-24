#ifndef _KERNEL_ENTRYPOINT
#define _KERNEL_ENTRYPOINT

#include <stdint.h>
#include "header/cpu/gdt.h"

extern uint32_t _linker_kernel_virtual_addr_start;
extern uint32_t _linker_kernel_virtual_addr_end;
extern uint32_t _linker_kernel_physical_addr_start;
extern uint32_t _linker_kernel_physical_addr_end;
extern uint32_t _linker_kernel_stack_top;

/**
 * Load GDT from gdtr and complete init for protected mode. This procedure implemented in asm.
 * Note: This procedure will not activate CPU interrupt flag
 * 
 * @param gdtr Pointer to already defined & initialized GDTR
 * @warning Invalid address / definition of GDT will cause bootloop after calling this procedure.
 */
extern void load_gdt(struct GDTR *gdtr);

/**
 * Set the TSS register pointing to GDT_TSS_SELECTOR with ring 0.
 */
extern void set_tss_register(void);

/**
 * Execute user program from kernel, one way jump.
 *
 * @param entry User entrypoint virtual address
 * @param stack User initial stack pointer
 */
extern void kernel_execute_user_program(uint32_t entry, uint32_t stack) __attribute__((noreturn));

#endif