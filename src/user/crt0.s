bits 32
section .user_header
global _user_header
extern _user_memory_end, _user_file_end
_user_header:
    dd 0x55534F4D
    dd _start
    dd _user_memory_end - 0x00400000
    dd _user_file_end - 0x00400000
section .text.start
global _start
extern main
SYS_EXIT equ 15
_start:
    cld
    call main
    mov eax, SYS_EXIT
    int 0x30
    cli
.hang:
    hlt
    jmp .hang
section .note.GNU-stack noalloc noexec nowrite progbits
