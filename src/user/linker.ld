ENTRY(_start)
PHDRS { text PT_LOAD FLAGS(5); data PT_LOAD FLAGS(6); }
SECTIONS
{
    . = 0x00400000;
    .user_header : { KEEP(*(.user_header)) } :text
    .text : { *(.text.start) *(.text*) } :text
    .rodata ALIGN(16) : { *(.rodata*) } :text
    .data ALIGN(4096) : { *(.data*) BYTE(0) } :data
    _user_file_end = .;
    .bss ALIGN(4096) (NOLOAD) : { *(COMMON) *(.bss*) } :data
    _user_memory_end = .;
    ASSERT(_user_memory_end - 0x00400000 <= 0x01000000, "user image exceeds 16 MiB limit")
    /DISCARD/ : { *(.comment) *(.note.GNU-stack) *(.eh_frame*) }
}
