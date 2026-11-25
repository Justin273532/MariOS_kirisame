bits 32
global loader           ; the entry symbol for ELF
global load_gdt         ; load GDT table
global set_tss_register ; load TSS selector into TR
extern kernel_setup ; kernel
extern _paging_kernel_page_directory
extern _paging_kernel_page_table
KERNEL_BASE equ 0xC0000000

KERNEL_STACK_SIZE equ 2097152        ; required 2 MiB kernel stack
MAGIC_NUMBER      equ 0x1BADB002     ; define the magic number constant
FLAGS             equ 0x0            ; multiboot flags
CHECKSUM          equ -MAGIC_NUMBER  ; calculate the checksum
                                     ; (magic number + checksum + flags should equal 0)

section .bss
align 16                             ; preserve GCC call-stack alignment
global kernel_stack
global kernel_stack_top
kernel_stack:                        ; label points to beginning of memory
    resb KERNEL_STACK_SIZE           ; reserve stack for the kernel
kernel_stack_top:

section .multiboot progbits alloc noexec nowrite align=4
align 4                              ; the code must be 4 byte aligned
    dd MAGIC_NUMBER                  ; write the magic number to the machine code,
    dd FLAGS                         ; the flags,
    dd CHECKSUM                      ; and the checksum


section .setup.text
; GRUB enters the physical address; symbols retain higher-half relocation.
loader equ (bootstrap - KERNEL_BASE)
; bootstrap: Entry point called by GRUB in 32-bit protected mode (paging OFF).
; Sets up a temporary identity mapping (0..4 MiB) AND higher-half mapping
; (0xC0000000..0xC0400000) plus a recursive PDE at index 1023, enables paging
; (CR0.PG + CR0.WP), and jumps to `higher_half` virtual addresses.
bootstrap:
    cli
    cld
    mov esi, ebx
    mov edi, _paging_kernel_page_directory - KERNEL_BASE
    xor eax, eax
    mov ecx, 1024
    rep stosd
    mov edi, _paging_kernel_page_table - KERNEL_BASE
    mov eax, 3
    mov ecx, 1024
.fill:
    stosd
    add eax, 0x1000
    loop .fill
    mov eax, _paging_kernel_page_table - KERNEL_BASE
    or eax, 3
    mov [_paging_kernel_page_directory - KERNEL_BASE], eax
    mov [_paging_kernel_page_directory - KERNEL_BASE + 768*4], eax
    mov eax, _paging_kernel_page_directory - KERNEL_BASE
    or eax, 3
    mov [_paging_kernel_page_directory - KERNEL_BASE + 1023*4], eax
    and eax, 0xFFFFF000
    mov cr3, eax
    mov eax, cr0
    or eax, 0x80010000             ; PG and supervisor write protection, no PSE
    mov cr0, eax
    mov eax, higher_half
    jmp eax

section .text
; higher_half: Runs after paging is enabled at virtual addresses >= 0xC0000000.
; Sets up the 2 MiB kernel stack, passes the Multiboot info pointer from ESI,
; and calls C `kernel_setup()`. Halts forever if `kernel_setup` ever returns.
higher_half:
    mov esp, kernel_stack_top
    xor ebp, ebp
    sub esp, 12
    push esi                     ; physical Multiboot info, stack aligned for GCC
    call kernel_setup
.loop:
    cli
    hlt
    jmp .loop

; More details: https://en.wikibooks.org/wiki/X86_Assembly/Protected_Mode
; load_gdt(struct GDTR *gdtr): Loads our Global Descriptor Table into GDTR,
; ensures CR0.PE (Protection Enable) is set, performs a far jump to reload CS
; with the kernel code selector (0x08), and reloads all data segment registers
; with the kernel data selector (0x10).
load_gdt:
    cli
    mov  eax, [esp+4]
    lgdt [eax] ; Load GDT from GDTDescriptor, eax at this line will point GDTR location

    ; Set bit-0 (Protection Enable bit-flag) in Control Register 0 (CR0)
    ; This is optional, as usually GRUB already start with protected mode flag enabled
    mov  eax, cr0
    or   eax, 1
    mov  cr0, eax

    ; Far jump to update cs register
    ; Warning: Invalid GDT will raise exception in following instruction below
    jmp 0x8:flush_cs
flush_cs:
    mov ax, 10h ; Update all segment register
    mov ss, ax
    mov ds, ax
    mov es, ax
    mov fs, ax
    mov gs, ax
    ret

; set_tss_register(): Loads the Task Register (TR) with the TSS selector (0x28).
; Required so the CPU knows which kernel stack (TSS.esp0/ss0) to switch to
; when an interrupt or syscall transitions from Ring 3 (user) to Ring 0 (kernel).
set_tss_register:
    mov ax, 0x28 | 0
    ltr ax
    ret

section .note.GNU-stack noalloc noexec nowrite progbits

section .text
; kernel_execute_user_program(void *entry, void *user_stack):
; Transitions from Ring 0 (kernel) to Ring 3 (user mode) by hand-crafting an
; IRET stack frame (SS=0x23, ESP, EFLAGS with IF=1, CS=0x1B, EIP), zeroing
; general-purpose registers, and executing `iret`.
global kernel_execute_user_program
kernel_execute_user_program:
    mov ecx, [esp+4]
    mov edx, [esp+8]
    mov ax, 0x23
    mov ds, ax
    mov es, ax
    mov fs, ax
    mov gs, ax
    push dword 0x23
    push edx
    push dword 0x202              ; IF=1, IOPL=0, DF=0
    push dword 0x1B
    push ecx
    xor eax, eax
    xor ebx, ebx
    xor ecx, ecx
    xor edx, edx
    xor esi, esi
    xor edi, edi
    xor ebp, ebp
    iret
