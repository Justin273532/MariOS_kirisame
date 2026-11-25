bits 32
section .text
extern main_interrupt_handler
global isr_stub_table

; call_generic_handler: Common assembly trampoline reached by all 64 IDT stubs.
; Saves segment registers + general-purpose registers (PUSHAD) to build a
; 68-byte InterruptFrame, fixes ESP for Ring-3 -> Ring-0 traps, switches to
; kernel data segments (0x10), copies the frame onto a 16-byte-aligned stack
; for C `main_interrupt_handler()`, writes back EAX as the syscall/ISR return
; value, restores all registers, pops int_number + error_code, and runs `iret`.
call_generic_handler:
    ; Four dword segment slots, then PUSHAD's edi,esi,ebp,esp,ebx,edx,ecx,eax.
    push ds
    and dword [esp], 0xFFFF
    push es
    and dword [esp], 0xFFFF
    push fs
    and dword [esp], 0xFFFF
    push gs
    and dword [esp], 0xFFFF
    pushad

    ; Chapter 4.1.0 correction: on inter-privilege interrupt (CPL 3 -> 0),
    ; capture the interrupted user ESP from the hardware stack frame into
    ; CPURegister.stack.esp ([esp+12]). POPAD ignores that slot on return.
    test dword [esp+60], 3
    jz .intraprivilege
    mov eax, [esp+68]
    mov [esp+12], eax
.intraprivilege:

    mov ax, 0x10
    mov ds, ax
    mov es, ax
    mov fs, ax
    mov gs, ax
    cld

    ; The interrupted stack can have arbitrary alignment. Pass a copy of the
    ; complete 68-byte InterruptFrame by value on a 16-byte aligned C stack.
    ; EBP is callee-saved and points to the original saved register frame.
    mov ebp, esp
    sub esp, 68
    and esp, -16
    mov edi, esp
    mov esi, ebp
    mov ecx, 17
    rep movsd
    call main_interrupt_handler
    ; Return EAX explicitly; the C argument remains a by-value 68-byte copy.
    mov [ebp+28], eax
    mov esp, ebp

    popad
    pop gs
    pop fs
    pop es
    pop ds
    add esp, 8
    ; IRET restores the interrupted IF and DF bits; do not enable IRQs early.
    iret

%macro no_error_code_interrupt_handler 1
interrupt_handler_%1:
    push dword 0
    push dword %1
    jmp call_generic_handler
%endmacro

%macro error_code_interrupt_handler 1
interrupt_handler_%1:
    push dword %1
    jmp call_generic_handler
%endmacro

%assign i 0
%rep 64
%if i = 8 || i = 10 || i = 11 || i = 12 || i = 13 || i = 14 || i = 17 || i = 21 || i = 29 || i = 30
    error_code_interrupt_handler i
%else
    no_error_code_interrupt_handler i
%endif
%assign i i+1
%endrep

section .rodata
align 4
isr_stub_table:
%assign i 0
%rep 64
    dd interrupt_handler_%+i
%assign i i+1
%endrep

section .note.GNU-stack noalloc noexec nowrite progbits
