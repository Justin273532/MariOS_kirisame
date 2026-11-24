ENTRY(loader)
KERNEL_BASE = 0xC0000000;
SECTIONS
{
    . = 0xC0100000;
    _linker_kernel_virtual_addr_start = .;
    _linker_kernel_physical_addr_start = . - KERNEL_BASE;
    .multiboot ALIGN(0x1000) : AT(ADDR(.multiboot) - KERNEL_BASE) { KEEP(*(.multiboot)) }
    .setup.text ALIGN(0x1000) : AT(ADDR(.setup.text) - KERNEL_BASE) { *(.setup.text) }
    .text ALIGN(0x1000) : AT(ADDR(.text) - KERNEL_BASE) { *(.text*) }
    .rodata ALIGN(0x1000) : AT(ADDR(.rodata) - KERNEL_BASE) { *(.rodata*) }
    .data ALIGN(0x1000) : AT(ADDR(.data) - KERNEL_BASE) { *(.data*) }
    .bss ALIGN(0x1000) : AT(ADDR(.bss) - KERNEL_BASE) { *(COMMON) *(.bss*) }
    _linker_kernel_stack_top = kernel_stack_top;
    _linker_kernel_virtual_addr_end = .;
    _linker_kernel_physical_addr_end = . - KERNEL_BASE;
    ASSERT(_linker_kernel_physical_addr_end <= 0x400000, "bootstrap kernel exceeds 4 MiB mapping")
    /DISCARD/ : { *(.comment) *(.note.GNU-stack) *(.eh_frame*) }
}
