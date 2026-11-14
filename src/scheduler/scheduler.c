#include "header/scheduler/scheduler.h"
#include "header/cpu/interrupt.h"
#include "header/cpu/portio.h"
#include "header/memory/paging.h"

#define PIT_MAX_FREQUENCY 1193182u
#define PIT_TIMER_FREQUENCY 1000u
#define PIT_COMMAND_REGISTER 0x43u
#define PIT_CHANNEL_0_DATA 0x40u
#define PIT_COMMAND_VALUE 0x36u

_Static_assert(offsetof(struct Context, eip) == 48, "Context EIP offset");
_Static_assert(offsetof(struct Context, eflags) == 52, "Context EFLAGS offset");
_Static_assert(offsetof(struct Context, cs) == 56, "Context CS offset");
_Static_assert(offsetof(struct Context, ss) == 60, "Context SS offset");
_Static_assert(offsetof(struct Context, page_directory_virtual_addr) == 64,
               "Context page-directory offset");
_Static_assert(sizeof(struct Context) == 68, "Context size");

static bool scheduler_initialized;
static uint32_t next_process_index;
static volatile uint32_t timer_interrupt_count;

void scheduler_init(void) {
    if (scheduler_initialized) return;

    uint32_t eflags;
    __asm__ volatile("pushfl; popl %0; cli" : "=r"(eflags) : : "memory");

    uint16_t counter = PIT_MAX_FREQUENCY / PIT_TIMER_FREQUENCY;
    out(PIT_COMMAND_REGISTER, PIT_COMMAND_VALUE);
    out(PIT_CHANNEL_0_DATA, (uint8_t)counter);
    out(PIT_CHANNEL_0_DATA, (uint8_t)(counter >> 8));
    out(PIC1_DATA, in(PIC1_DATA) & ~(1u << IRQ_TIMER));

    next_process_index = 0;
    timer_interrupt_count = 0;
    scheduler_initialized = true;
    if (eflags & CPU_EFLAGS_FLAG_INTERRUPT_ENABLE)
        __asm__ volatile("sti" : : : "memory");
}

void scheduler_handle_timer_interrupt(void) {
    ++timer_interrupt_count;
}

uint32_t scheduler_get_timer_interrupt_count(void) {
    return timer_interrupt_count;
}

struct ProcessControlBlock *scheduler_select_next_process(void) {
    uint32_t start = next_process_index;
    struct ProcessControlBlock *current = process_get_current_running_pcb_pointer();
    if (current) {
        for (uint32_t i = 0; i < PROCESS_COUNT_MAX; ++i) {
            if (process_get_process_slot(i) == current) {
                start = (i + 1) % PROCESS_COUNT_MAX;
                break;
            }
        }
    }
    for (uint32_t i = 0; i < PROCESS_COUNT_MAX; ++i) {
        uint32_t index = (start + i) % PROCESS_COUNT_MAX;
        struct ProcessControlBlock *pcb = process_get_process_slot(index);
        if (pcb && pcb->metadata.active &&
            (pcb->metadata.state == PROCESS_STATE_READY ||
             pcb->metadata.state == PROCESS_STATE_RUNNING)) {
            next_process_index = (index + 1) % PROCESS_COUNT_MAX;
            return pcb;
        }
    }
    return NULL;
}

void scheduler_save_context_to_current_running_pcb(struct Context context) {
    struct ProcessControlBlock *current = process_get_current_running_pcb_pointer();
    if (current) current->context = context;
}

void scheduler_switch_to_next_process(void) {
    struct ProcessControlBlock *current = process_get_current_running_pcb_pointer();
    struct ProcessControlBlock *next = scheduler_select_next_process();
    if (!next)
        for (;;) __asm__ volatile("cli; hlt");

    if (!current || current != next) {
        if (!process_set_current_running_pcb_pointer(next))
            for (;;) __asm__ volatile("cli; hlt");
        paging_use_page_directory(next->context.page_directory_virtual_addr);
        if (paging_get_current_page_directory_addr() !=
            next->context.page_directory_virtual_addr) {
            if (current) {
                paging_use_page_directory(current->context.page_directory_virtual_addr);
                (void)process_set_current_running_pcb_pointer(current);
            }
            for (;;) __asm__ volatile("cli; hlt");
        }
    }

    next = process_get_current_running_pcb_pointer();
    if (!next)
        for (;;) __asm__ volatile("cli; hlt");
    process_context_switch(next->context);
}
