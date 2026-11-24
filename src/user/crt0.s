bits 32
section .text.start
global _start
extern main

; Basic C Runtime (crt0.o) for MariOS MXEF executables.
; Kernel sets up user stack on entry:
;   [esp + 0] = argc (int)
;   [esp + 4] = argv (char **)
_start:
    cld
    xor ebp, ebp
    mov eax, [esp]        ; argc
    mov ebx, [esp + 4]    ; argv
    push ebx              ; arg2: char **argv
    push eax              ; arg1: int argc
    call main
    add esp, 8
    mov ebx, eax          ; exit code returned by main()
    mov eax, 12           ; SYS_EXIT
    int 0x30
.hang:
    jmp .hang

section .note.GNU-stack noalloc noexec nowrite progbits
