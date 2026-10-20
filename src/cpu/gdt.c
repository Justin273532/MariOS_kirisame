#include "header/cpu/gdt.h"

_Static_assert(sizeof(struct SegmentDescriptor) == 8, "GDT descriptor size");
_Static_assert(sizeof(struct GDTR) == 6, "32-bit GDTR size");

struct GlobalDescriptorTable global_descriptor_table = {
    .table = {
        [1] = {
            .segment_low = 0xFFFF, .type_bit = 0xA, .non_system = 1,
            .present = 1, .segment_high = 0xF, .default_32 = 1,
            .granularity = 1,
        },
        [2] = {
            .segment_low = 0xFFFF, .type_bit = 0x2, .non_system = 1,
            .present = 1, .segment_high = 0xF, .default_32 = 1,
            .granularity = 1,
        },
    },
};

struct GDTR _gdt_gdtr = {
    .size = sizeof(global_descriptor_table) - 1,
    .address = &global_descriptor_table,
};
