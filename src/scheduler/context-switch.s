bits 32
section .text
global process_context_switch

process_context_switch:
    lea eax, [esp+4]

    push dword [eax+60]
    push dword [eax+12]
    push dword [eax+52]
    push dword [eax+56]
    push dword [eax+48]

    mov dx, [eax+32]
    mov gs, dx
    mov dx, [eax+36]
    mov fs, dx
    mov dx, [eax+40]
    mov es, dx
    mov dx, [eax+44]
    mov ds, dx

    mov edi, [eax]
    mov esi, [eax+4]
    mov ebx, [eax+16]
    mov edx, [eax+20]
    mov ecx, [eax+24]
    mov ebp, [eax+8]
    mov eax, [eax+28]
    iret

section .note.GNU-stack noalloc noexec nowrite progbits
