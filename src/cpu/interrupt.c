#include "header/cpu/interrupt.h"
#include "header/cpu/gdt.h"
#include "header/memory/paging.h"
#include "header/user/syscall.h"
#include "header/cpu/portio.h"
#include "header/driver/keyboard.h"
#include "header/scheduler/scheduler.h"

_Static_assert(sizeof(struct CPURegister) == 48, "ISR register frame size");
_Static_assert(sizeof(struct InterruptFrame) == 68, "ISR frame copied by assembly");
_Static_assert(offsetof(struct InterruptFrame, int_number) == 48, "ISR vector offset");
_Static_assert(offsetof(struct CPURegister, stack.ebp) == 8, "PUSHAD EBP offset");
_Static_assert(offsetof(struct CPURegister, stack.esp) == 12, "PUSHAD ESP offset");

volatile uint32_t interrupt_test_count;

void io_wait(void) {
    out(0x80, 0);
}

void pic_ack(uint8_t irq) {
    if (irq >= 8)
        out(PIC2_COMMAND, PIC_ACK);
    out(PIC1_COMMAND, PIC_ACK);
}

void pic_remap(void) {
    out(PIC1_COMMAND, ICW1_INIT | ICW1_ICW4);
    io_wait();
    out(PIC2_COMMAND, ICW1_INIT | ICW1_ICW4);
    io_wait();
    out(PIC1_DATA, PIC1_OFFSET);
    io_wait();
    out(PIC2_DATA, PIC2_OFFSET);
    io_wait();
    out(PIC1_DATA, 1 << IRQ_CASCADE);
    io_wait();
    out(PIC2_DATA, IRQ_CASCADE);
    io_wait();
    out(PIC1_DATA, ICW4_8086);
    io_wait();
    out(PIC2_DATA, ICW4_8086);
    io_wait();
    out(PIC1_DATA, PIC_DISABLE_ALL_MASK);
    out(PIC2_DATA, PIC_DISABLE_ALL_MASK);
}

_Static_assert(sizeof(struct TSSEntry) == 104, "32-bit TSS size");
_Static_assert(offsetof(struct TSSEntry, iomap_base) == 102, "TSS I/O map offset");

static uint8_t privilege_stack[16384] __attribute__((aligned(16)));
struct TSSEntry _interrupt_tss_entry = {
    .ss0  = GDT_KERNEL_DATA_SEGMENT_SELECTOR,
    .iomap_base = sizeof(struct TSSEntry),
};

void set_tss_kernel_current_stack(void) {
    /* A dedicated ring-0 stack does not depend on GCC retaining EBP at -O2. */
    _interrupt_tss_entry.esp0 = (uintptr_t)(privilege_stack + sizeof(privilege_stack));
}


void activate_keyboard_interrupt(void) {
    out(PIC1_DATA, in(PIC1_DATA) & ~(1 << IRQ_KEYBOARD));
}

uint32_t main_interrupt_handler(struct InterruptFrame frame) {
    if (frame.int_number == PIC1_OFFSET + IRQ_TIMER) {
        scheduler_handle_timer_interrupt();
        pic_ack(IRQ_TIMER);
        struct ProcessControlBlock *current = process_get_current_running_pcb_pointer();
        if (current && (frame.int_stack.cs & 3) == 3) {
            struct Context context = current->context;
            context.cpu = frame.cpu;
            context.eip = frame.int_stack.eip;
            context.eflags = frame.int_stack.eflags;
            context.cs = frame.int_stack.cs;
            scheduler_save_context_to_current_running_pcb(context);
            scheduler_switch_to_next_process();
        }
    } else if (frame.int_number == PIC1_OFFSET + IRQ_KEYBOARD) {
        keyboard_isr();
    } else if (frame.int_number >= PIC1_OFFSET &&
               frame.int_number < PIC2_OFFSET + 8) {
        pic_ack(frame.int_number - PIC1_OFFSET);
    } else if (frame.int_number == 0x30) {
        if ((frame.int_stack.cs & 3) == 3)
            return syscall_dispatch(frame.cpu.general.eax, frame.cpu.general.ebx,
                                    frame.cpu.general.ecx, frame.cpu.general.edx);
        ++interrupt_test_count;
    } else if (frame.int_number == 14) {
        uint32_t address;
        __asm__ volatile("mov %%cr2, %0" : "=r"(address));
        if (paging_handle_page_fault(address, frame.int_stack.error_code)) return frame.cpu.general.eax;
        static const char failed[] = "CPU EXCEPTION 0x0E invalid page fault\n";
        for (uint32_t i = 0; i < sizeof(failed) - 1; ++i) out(0xE9, failed[i]);
        for (;;) __asm__ volatile("cli; hlt");
    } else if (frame.int_number < 32) {
        static const char message[] = "CPU EXCEPTION 0x";
        static const char hex[] = "0123456789ABCDEF";
        for (uint32_t i = 0; i < sizeof(message) - 1; ++i)
            out(0xE9, message[i]);
        out(0xE9, hex[(frame.int_number >> 4) & 15]);
        out(0xE9, hex[frame.int_number & 15]);
        out(0xE9, '\n');
        for (;;)
            __asm__ volatile("cli; hlt");
    }
    return frame.cpu.general.eax;
}
