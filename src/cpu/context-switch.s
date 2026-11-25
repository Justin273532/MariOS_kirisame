bits 32
section .text
global process_context_switch

; Resumes a Ring-3 user process from a `struct Context` passed by value on the
; kernel stack ([esp + 4]). Builds a 5-dword hardware IRET frame (SS, user ESP,
; EFLAGS, user CS 0x1B, EIP), reloads GS/FS/ES and general-purpose registers,
; pops user EAX and DS last, and runs `iret` to switch back to user mode.
; Offsets (verified by _Static_assert in scheduler.c):
;   +0  edi      +4  esi      +8  ebp      +12 esp (user)
;   +16 ebx      +20 edx      +24 ecx      +28 eax
;   +32 gs       +36 fs       +40 es       +44 ds
;   +48 eip      +52 eflags   +56 page_directory_virtual_addr
process_context_switch:
    lea eax, [esp + 4]

    ; Build Ring-3 IRET frame on kernel stack: SS, ESP, EFLAGS, CS, EIP
    push dword [eax + 44]       ; SS = user data segment selector (0x23)
    push dword [eax + 12]       ; user ESP
    push dword [eax + 52]       ; EFLAGS (IF=1, IOPL=0)
    push dword 0x1B             ; CS = GDT_USER_CODE_SEGMENT_SELECTOR | 3
    push dword [eax + 48]       ; EIP

    ; Load extra segment registers while DS is still kernel data (0x10)
    mov cx, [eax + 32]
    mov gs, cx
    mov cx, [eax + 36]
    mov fs, cx
    mov cx, [eax + 40]
    mov es, cx

    ; Stage user DS and user EAX on stack (SS = 0x10) to load last
    push dword [eax + 44]
    push dword [eax + 28]

    ; Restore general-purpose and index registers
    mov edi, [eax + 0]
    mov esi, [eax + 4]
    mov ebp, [eax + 8]
    mov ebx, [eax + 16]
    mov edx, [eax + 20]
    mov ecx, [eax + 24]

    ; Restore EAX and DS, then transfer control to user process via IRET
    pop eax
    pop ds
    iret

section .note.GNU-stack noalloc noexec nowrite progbits
