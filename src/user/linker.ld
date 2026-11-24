ENTRY(_start)
PHDRS {
    text   PT_LOAD FLAGS(5);
    rodata PT_LOAD FLAGS(4);
    data   PT_LOAD FLAGS(6);
}
SECTIONS
{
    . = 0x00400000;
    .text ALIGN(4096) : { *(.text.start) *(.text*) } :text
    .rodata ALIGN(4096) : { *(.rodata*) } :rodata
    .data ALIGN(4096) : { *(.data*) } :data
    .bss ALIGN(4096) (NOLOAD) : { *(COMMON) *(.bss*) } :data
    _user_memory_end = ALIGN(4096);
    ASSERT(_user_memory_end - 0x00400000 <= 0x04000000, "user image exceeds 64 MiB limit")
    /DISCARD/ : { *(.comment) *(.note.GNU-stack) *(.eh_frame*) *(.user_header) }
}
