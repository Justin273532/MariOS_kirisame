#include "test_support.h"
#include "header/scheduler/scheduler.h"
void kernel_test_run(void) {
    struct GDTR actual_gdt;
    struct IDTR actual_idt;
    uint16_t cs, ds, es, fs, gs, ss;
    __asm__ volatile("sgdt %0" : "=m"(actual_gdt));
    __asm__ volatile("sidt %0" : "=m"(actual_idt));
    __asm__ volatile("mov %%cs,%0" : "=r"(cs));
    __asm__ volatile("mov %%ds,%0" : "=r"(ds));
    __asm__ volatile("mov %%es,%0" : "=r"(es));
    __asm__ volatile("mov %%fs,%0" : "=r"(fs));
    __asm__ volatile("mov %%gs,%0" : "=r"(gs));
    __asm__ volatile("mov %%ss,%0" : "=r"(ss));
    require(actual_gdt.size == _gdt_gdtr.size && actual_gdt.address == _gdt_gdtr.address,
            "FAIL actual GDTR");
    require(actual_idt.size == _idt_idtr.size && actual_idt.address == _idt_idtr.address,
            "FAIL actual IDTR");
    const uint8_t expected_gdt[5][8] = {
        {0, 0, 0, 0, 0, 0, 0, 0},
        {0xFF, 0xFF, 0, 0, 0, 0x9A, 0xCF, 0},
        {0xFF, 0xFF, 0, 0, 0, 0x92, 0xCF, 0},
        {0xFF, 0xFF, 0, 0, 0, 0xFA, 0xCF, 0},
        {0xFF, 0xFF, 0, 0, 0, 0xF2, 0xCF, 0},
    };
    const uint8_t *gdt_bytes = (const uint8_t *)actual_gdt.address;
    for (uint32_t entry = 0; entry < 5; ++entry)
        for (uint32_t byte = 0; byte < 8; ++byte) {
            uint8_t value = gdt_bytes[entry * 8 + byte];
            if (entry != 0 && byte == 5) value &= 0xFE;
            require(value == expected_gdt[entry][byte], "FAIL GDT descriptor bytes");
        }
    require(cs == 8 && ds == 16 && es == 16 && fs == 16 && gs == 16 && ss == 16,
            "FAIL actual segment selectors");
    extern uint8_t kernel_stack[], kernel_stack_top[];
    require((uintptr_t)kernel_stack_top - (uintptr_t)kernel_stack == 2097152,
            "FAIL required 2 MiB kernel stack");
    uint16_t task_register;
    __asm__ volatile("str %0" : "=r"(task_register));
    require(task_register == GDT_TSS_SELECTOR, "FAIL loaded task register");
    const struct SegmentDescriptor *tss = &actual_gdt.address->table[5];
    uint32_t tss_base = tss->base_low | ((uint32_t)tss->base_mid << 16) | ((uint32_t)tss->base_high << 24);
    require(tss_base == (uintptr_t)&_interrupt_tss_entry && tss->segment_low == sizeof(struct TSSEntry) - 1 &&
            tss->present && tss->type_bit == 0xB && !tss->default_32 && !tss->granularity,
            "FAIL actual TSS descriptor encoding");
    require(_interrupt_tss_entry.ss0 == 0x10 && _interrupt_tss_entry.esp0 &&
            !(_interrupt_tss_entry.esp0 & 15) && _interrupt_tss_entry.iomap_base == sizeof(struct TSSEntry),
            "FAIL safe kernel stack and denied user I/O map");
    uint32_t before = interrupt_test_count;
    uint32_t flags;
    __asm__ volatile("int $0x30" : : : "memory");
    __asm__ volatile("pushfl; popl %0" : "=r"(flags));
    require(interrupt_test_count == before + 1, "FAIL software interrupt dispatch");
    require((flags & 0x200) != 0, "FAIL interrupt return IF");
    scheduler_init();
    uint32_t timer_interrupts = scheduler_get_timer_interrupt_count();
    while (scheduler_get_timer_interrupt_count() == timer_interrupts)
        __asm__ volatile("hlt");
    require(scheduler_get_timer_interrupt_count() > timer_interrupts,
            "FAIL PIT timer interrupt");
    log_line("PASS GDT/segments/IDT/software-interrupt/IRET");
    volatile uint16_t *video = (volatile uint16_t *)FRAMEBUFFER_MEMORY_OFFSET;
    framebuffer_clear();
    for (uint32_t i = 0; i < 2000; ++i)
        require(video[i] == 0x0700, "FAIL framebuffer clear");
    framebuffer_write(2, 3, 'Q', 0xA, 1);
    require(video[163] == 0x1A51, "FAIL framebuffer write");
    framebuffer_set_cursor(2, 3);
    out(CURSOR_PORT_CMD, 0x0F);
    uint16_t cursor = in(CURSOR_PORT_DATA);
    out(CURSOR_PORT_CMD, 0x0E);
    cursor |= (uint16_t)in(CURSOR_PORT_DATA) << 8;
    require(cursor == 163, "FAIL hardware cursor");
    framebuffer_clear();
    framebuffer_putc('K', 15);
    for (uint32_t i = 0; i < 30; ++i) framebuffer_putc('\n', 15);
    framebuffer_putc('Z', 15);
    require(video[0] == 0x0700 && video[24 * 80] == 0x0F5A, "FAIL newline scrolling");
    framebuffer_clear();
    for (uint32_t i = 0; i < 80; ++i) framebuffer_putc('x', 15);
    framebuffer_putc('y', 15);
    framebuffer_putc('\b', 15); framebuffer_putc('\b', 15); framebuffer_putc('Z', 15);
    require(video[79] == 0x0F5A && video[80] == 0x0F20, "FAIL wrapped line backspace");
    framebuffer_clear();
    log_line("PASS framebuffer VRAM/cursor/terminal scrolling/wrapped backspace");
    extern void keyboard_decoder_tests(void (*check)(bool, const char *));
    extern void keyboard_qmp_tests(void (*check)(bool, const char *));
    keyboard_decoder_tests(require);
    log_line("PASS keyboard decoder/modifiers/locks/sequences/FIFO/overflow");
    keyboard_qmp_tests(require);
    log_line("PASS 25 QMP keyboard cases through real IRQ1");
    finish(true);
}

