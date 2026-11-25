#include "header/cpu/idt.h"
#include "header/cpu/gdt.h"
#include "header/stdlib/string.h"

_Static_assert(sizeof(struct IDTGate) == 8, "IDT gate size");
_Static_assert(sizeof(struct IDTR) == 6, "32-bit IDTR size");

static struct InterruptDescriptorTable interrupt_descriptor_table;
struct IDTR _idt_idtr = {
    .size = sizeof(interrupt_descriptor_table) - 1,
    .address = &interrupt_descriptor_table,
};

/*
 * set_interrupt_gate: Encodes a 32-bit ISR address, GDT code selector, and
 * privilege level (DPL 0 for kernel-only, DPL 3 for user syscalls) into an
 * 8-byte x86 IDTGate descriptor (splitting the handler address into low/high 16 bits).
 */
void set_interrupt_gate(uint8_t int_vector, void *handler_address,
                        uint16_t gdt_seg_selector, uint8_t privilege) {
    uintptr_t handler = (uintptr_t)handler_address;
    struct IDTGate *gate = &interrupt_descriptor_table.table[int_vector];
    *gate = (struct IDTGate) {
        .offset_low = handler & 0xFFFF,
        .segment = gdt_seg_selector,
        ._r_bit_1 = INTERRUPT_GATE_R_BIT_1,
        ._r_bit_2 = INTERRUPT_GATE_R_BIT_2,
        .gate_32 = 1,
        ._r_bit_3 = INTERRUPT_GATE_R_BIT_3,
        .privilege = privilege & 3,
        .valid_bit = 1,
        .offset_high = handler >> 16,
    };
}

/*
 * initialize_idt: Populates IDT vectors 0..63 with the assembly stubs from
 * `isr_stub_table` (DPL 0), opens vector 0x30 with DPL 3 so Ring-3 user programs
 * can invoke syscalls via `int $0x30`, loads IDTR (`lidt`), and enables IRQs (`sti`).
 */
void initialize_idt(void) {
    memset(&interrupt_descriptor_table, 0, sizeof(interrupt_descriptor_table));
    for (uint32_t i = 0; i < ISR_STUB_TABLE_LIMIT; ++i)
        set_interrupt_gate(i, isr_stub_table[i], GDT_KERNEL_CODE_SEGMENT_SELECTOR, 0);
    set_interrupt_gate(0x30, isr_stub_table[0x30], GDT_KERNEL_CODE_SEGMENT_SELECTOR, 3);
    __asm__ volatile("lidt %0" : : "m"(_idt_idtr) : "memory");
    __asm__ volatile("sti");
}
