bits 32
section .text.start
global _start
extern main
_start:
    ; The executable starts with instructions, with no header.
    cld
    call main
.hang:
    jmp .hang
section .note.GNU-stack noalloc noexec nowrite progbits
