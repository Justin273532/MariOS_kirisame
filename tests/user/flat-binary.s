; An independently assembled, headerless program using syscall ABI.
bits 32
org 0x00400000
    mov eax, 6
    mov ebx, message
    mov ecx, message_end - message
    mov edx, 15
    int 0x30
.loop:
    pause
    jmp .loop
message: db "FLAT BINARY PASS", 10
message_end:
