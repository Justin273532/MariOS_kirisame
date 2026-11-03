#include "header/cpu/interrupt.h"
#include "header/cpu/portio.h"
#include "header/driver/keyboard.h"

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

struct TSSEntry _interrupt_tss_entry = {
    .ss0  = GDT_KERNEL_DATA_SEGMENT_SELECTOR,
};

void set_tss_kernel_current_stack(void) {
    uint32_t stack_ptr;
    // Reading base stack frame instead esp
    __asm__ volatile ("mov %%ebp, %0": "=r"(stack_ptr) : /* <Empty> */);
    // Add 8 because 4 for ret address and other 4 is for stack_ptr variable
    _interrupt_tss_entry.esp0 = stack_ptr + 8; 
}


void activate_keyboard_interrupt(void) {
    out(PIC1_DATA, in(PIC1_DATA) & ~(1 << IRQ_KEYBOARD));
}

void main_interrupt_handler(struct InterruptFrame frame) {
    if (frame.int_number == PIC1_OFFSET + IRQ_KEYBOARD) {
        keyboard_isr();
    } else if (frame.int_number >= PIC1_OFFSET &&
               frame.int_number < PIC2_OFFSET + 8) {
        pic_ack(frame.int_number - PIC1_OFFSET);
    } else if (frame.int_number == 0x30) {
        ++interrupt_test_count;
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
}
