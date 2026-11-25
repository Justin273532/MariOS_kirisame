#include "header/cpu/gdt.h"
#include "header/cpu/interrupt.h"

_Static_assert(sizeof(struct SegmentDescriptor) == 8, "GDT descriptor size");
_Static_assert(sizeof(struct GDTR) == 6, "32-bit GDTR size");

struct GlobalDescriptorTable global_descriptor_table = {
    .table = {
        {
            .segment_low = 0,
            .base_low = 0,
            .base_mid = 0,
            .type_bit = 0,
            .non_system = 0,
            .privilege = 0,
            .present = 0,
            .segment_high = 0,
            .available = 0,
            .long_mode = 0,
            .default_32 = 0,
            .granularity = 0,
            .base_high = 0,
        },
        /* Index 1: Kernel code, base 0, limit 0xFFFFF, DPL 0. */
        {
            .segment_low = 0xFFFF,
            .base_low = 0,
            .base_mid = 0,
            .type_bit = 0xA,
            .non_system = 1,
            .privilege = 0,
            .present = 1,
            .segment_high = 0xF,
            .available = 0,
            .long_mode = 0,
            .default_32 = 1,
            .granularity = 1,
            .base_high = 0,
        },
        /* Index 2: Kernel data, base 0, limit 0xFFFFF, DPL 0. */
        {
            .segment_low = 0xFFFF,
            .base_low = 0,
            .base_mid = 0,
            .type_bit = 0x2,
            .non_system = 1,
            .privilege = 0,
            .present = 1,
            .segment_high = 0xF,
            .available = 0,
            .long_mode = 0,
            .default_32 = 1,
            .granularity = 1,
            .base_high = 0,
        },
        /* Flat ring-3 code and data; selectors acquire RPL 3 on entry. */
        {
            .segment_low = 0xFFFF, .segment_high = 0xF,
            .type_bit = 0xA, .non_system = 1, .privilege = 3,
            .present = 1, .default_32 = 1, .granularity = 1,
        },
        {
            .segment_low = 0xFFFF, .segment_high = 0xF,
            .type_bit = 0x2, .non_system = 1, .privilege = 3,
            .present = 1, .default_32 = 1, .granularity = 1,
        },
        {
            .segment_high      = ((sizeof(struct TSSEntry) - 1) >> 16) & 0xF,
            .segment_low       = sizeof(struct TSSEntry) - 1,
            .base_high         = 0,
            .base_mid          = 0,
            .base_low          = 0,
            .non_system        = 0,    // S bit
            .type_bit          = 0x9,
            .privilege         = 0,    // DPL
            .present           = 1,
            .default_32        = 0,    // Reserved for a 32-bit available TSS
            .long_mode         = 0,    // L bit
            .granularity       = 0,    // G bit
        },
        {0}

    },
};

struct GDTR _gdt_gdtr = {
    .size = sizeof(global_descriptor_table) - 1,
    .address = &global_descriptor_table,
};

/*
 * gdt_install_tss: Patches the 24-bit/32-bit base address of `_interrupt_tss_entry`
 * into GDT entry 5 (the Task State Segment descriptor). Must be called before
 * `set_tss_register()` (`ltr 0x28`) so the CPU can locate TSS.esp0 on Ring 3->0 traps.
 */
void gdt_install_tss(void) {
    uint32_t base = (uint32_t) &_interrupt_tss_entry;
    global_descriptor_table.table[5].base_high = (base & (0xFF << 24)) >> 24;
    global_descriptor_table.table[5].base_mid  = (base & (0xFF << 16)) >> 16;
    global_descriptor_table.table[5].base_low  = base & 0xFFFF;
}
