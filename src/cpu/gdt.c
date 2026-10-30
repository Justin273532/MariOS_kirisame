#include "header/cpu/gdt.h"

_Static_assert(sizeof(struct SegmentDescriptor) == 8, "GDT descriptor size");
_Static_assert(sizeof(struct GDTR) == 6, "32-bit GDTR size");

struct GlobalDescriptorTable global_descriptor_table = {
    .table = {
        /* Index 0: Null descriptor (Book section 0.3.2). */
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
    },
};

struct GDTR _gdt_gdtr = {
    .size = sizeof(global_descriptor_table) - 1,
    .address = &global_descriptor_table,
};
