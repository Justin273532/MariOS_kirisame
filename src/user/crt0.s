bits 32
section .text.start
global _start
extern main

; C runtime entry stub (crt0.o) linked at the start of every MariOS MXEF binary.
; Reads `argc` and `argv` staged on the user stack by the kernel ([esp], [esp + 4]),
; clears DF and EBP, calls `main(argc, argv)`, and passes its return code to the
; kernel via `SYS_EXIT` (int 0x30, EAX=12) so processes always terminate cleanly.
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
