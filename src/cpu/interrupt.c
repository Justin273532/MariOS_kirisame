#include "header/cpu/interrupt.h"
#include "header/cpu/portio.h"
#include "header/driver/keyboard.h"

_Static_assert(sizeof(struct CPURegister) == 48, "ISR register frame size");
_Static_assert(sizeof(struct InterruptFrame) == 68, "ISR frame size");
_Static_assert(offsetof(struct InterruptFrame, int_number) == 48, "ISR vector offset");
_Static_assert(offsetof(struct CPURegister, stack.ebp) == 8, "PUSHAD EBP offset");
_Static_assert(offsetof(struct CPURegister, stack.esp) == 12, "PUSHAD ESP offset");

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

void activate_keyboard_interrupt(void) {
    out(PIC1_DATA, in(PIC1_DATA) & ~(1 << IRQ_KEYBOARD));
}

void main_interrupt_handler(struct InterruptFrame frame) {
    if (frame.int_number == PIC1_OFFSET + IRQ_KEYBOARD) {
        keyboard_isr();
    } else if (frame.int_number >= PIC1_OFFSET &&
               frame.int_number < PIC2_OFFSET + 8) {
        pic_ack(frame.int_number - PIC1_OFFSET);
    }
    /* Other vectors return through IRET, including Book 1.2.4's int $0x4. */
}
