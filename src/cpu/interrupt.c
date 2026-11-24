#include "header/cpu/interrupt.h"
#include "header/cpu/gdt.h"
#include "header/memory/paging.h"
#include "header/user/syscall.h"
#include "header/cpu/portio.h"
#include "header/driver/keyboard.h"
#include "header/driver/mouse.h"
#include "header/driver/speaker.h"
#include "header/driver/sb16.h"
#include "header/driver/rtl8139.h"
#include "header/driver/vbe.h"
#include "header/driver/compositor.h"
#include "header/process/process.h"
#include "header/scheduler/scheduler.h"

_Static_assert(sizeof(struct CPURegister) == 48, "ISR register frame size");
_Static_assert(sizeof(struct InterruptFrame) == 68, "ISR frame copied by assembly");
_Static_assert(offsetof(struct InterruptFrame, int_number) == 48, "ISR vector offset");
_Static_assert(offsetof(struct CPURegister, stack.ebp) == 8, "PUSHAD EBP offset");
_Static_assert(offsetof(struct CPURegister, stack.esp) == 12, "PUSHAD ESP offset");

volatile uint32_t interrupt_test_count;
volatile uint32_t pit_tick_count;

void io_wait(void) {
    out(0x80, 0);
}

void pic_ack(uint8_t irq) {
    if (irq >= 8)
        out(PIC2_COMMAND, PIC_ACK);
    out(PIC1_COMMAND, PIC_ACK);
}

void pic_remap(void) {
    out(PIC1_COMMAND, ICW1_INIT | ICW1_ICW4);
    io_wait();
    out(PIC2_COMMAND, ICW1_INIT | ICW1_ICW4);
    io_wait();
    out(PIC1_DATA, PIC1_OFFSET);
    io_wait();
    out(PIC2_DATA, PIC2_OFFSET);
    io_wait();
    out(PIC1_DATA, 1 << IRQ_CASCADE);
    io_wait();
    out(PIC2_DATA, IRQ_CASCADE);
    io_wait();
    out(PIC1_DATA, ICW4_8086);
    io_wait();
    out(PIC2_DATA, ICW4_8086);
    io_wait();
    out(PIC1_DATA, PIC_DISABLE_ALL_MASK);
    out(PIC2_DATA, PIC_DISABLE_ALL_MASK);
}

_Static_assert(sizeof(struct TSSEntry) == 104, "32-bit TSS size");
_Static_assert(offsetof(struct TSSEntry, iomap_base) == 102, "TSS I/O map offset");

static uint8_t privilege_stack[65536] __attribute__((aligned(16)));
struct TSSEntry _interrupt_tss_entry = {
    .ss0  = GDT_KERNEL_DATA_SEGMENT_SELECTOR,
    .iomap_base = sizeof(struct TSSEntry),
};

void set_tss_kernel_current_stack(void) {
    _interrupt_tss_entry.esp0 = (uintptr_t)(privilege_stack + sizeof(privilege_stack));
}

void activate_keyboard_interrupt(void) {
    out(PIC1_DATA, in(PIC1_DATA) & ~(1 << IRQ_KEYBOARD));
}

void activate_timer_interrupt(void) {
    uint32_t flags;
    __asm__ volatile("pushfl; popl %0; cli" : "=r"(flags) : : "memory");
    uint32_t pit_timer_counter_to_fire = PIT_TIMER_COUNTER;
    out(PIT_COMMAND_REGISTER_PIO, PIT_COMMAND_VALUE);
    out(PIT_CHANNEL_0_DATA_PIO, (uint8_t)(pit_timer_counter_to_fire & 0xFFu));
    out(PIT_CHANNEL_0_DATA_PIO, (uint8_t)((pit_timer_counter_to_fire >> 8) & 0xFFu));
    out(PIC1_DATA, in(PIC1_DATA) & ~(1 << IRQ_TIMER));
    __asm__ volatile("pushl %0; popfl" : : "r"(flags) : "memory", "cc");
}

static void debug_print(const char *s) {
    while (*s) out(0xE9, *s++);
}

static void handle_fatal_exception(struct InterruptFrame *frame, const char *detail) {
    static const char hex[] = "0123456789ABCDEF";
    debug_print("CPU EXCEPTION 0x");
    out(0xE9, hex[(frame->int_number >> 4) & 15]);
    out(0xE9, hex[frame->int_number & 15]);
    if (detail) {
        out(0xE9, ' ');
        debug_print(detail);
    }
    out(0xE9, '\n');

    /* Contain Ring-3 faults: terminate only the faulting process when others exist. */
    if ((frame->int_stack.cs & 3u) == 3u) {
        struct ProcessControlBlock *cur = process_get_current_running_pcb_pointer();
        if (cur != NULL)
            (void)process_destroy(cur->metadata.pid);
        if (process_get_active_count() > 0)
            scheduler_switch_to_next_process();
    }
    for (;;)
        __asm__ volatile("cli; hlt");
}

uint32_t main_interrupt_handler(struct InterruptFrame frame) {
    if (frame.int_number == PIC1_OFFSET + IRQ_TIMER) {
        ++pit_tick_count;
        speaker_tick();
        if (vbe_is_active() && !vbe_is_fullscreen() && (pit_tick_count % 100u) == 0u) {
            vbe_draw_taskbar();
            vbe_present_rect(0, (int32_t)VBE_TASKBAR_Y, (int32_t)VBE_WIDTH, (int32_t)VBE_TASKBAR_H);
        }
        pic_ack(IRQ_TIMER);
        if ((frame.int_stack.cs & 3u) == 3u && process_get_current_running_pcb_pointer() != NULL) {
            struct Context ctx = {
                .cpu = frame.cpu,
                .eip = frame.int_stack.eip,
                .eflags = frame.int_stack.eflags,
                .page_directory_virtual_addr = paging_get_current_page_directory_addr(),
            };
            scheduler_save_context_to_current_running_pcb(ctx);
            scheduler_switch_to_next_process();
        }
    } else if (frame.int_number == PIC1_OFFSET + IRQ_KEYBOARD) {
        keyboard_isr();
        if (keyboard_consume_ctrl_c()) {
            /* If a parent (e.g. shell) is blocked waiting on a foreground child, kill that child! */
            uint32_t victim_pid = 0;
            for (uint32_t i = 0; i < PROCESS_COUNT_MAX; ++i) {
                if (_process_list[i].metadata.state == PROCESS_STATE_BLOCKED &&
                    _process_list[i].metadata.waiting_on_pid != 0) {
                    victim_pid = _process_list[i].metadata.waiting_on_pid;
                    break;
                }
            }
            if (victim_pid != 0) {
                struct ProcessControlBlock *cur = process_get_current_running_pcb_pointer();
                bool killed_cur = (cur != NULL && cur->metadata.pid == victim_pid);
                (void)process_destroy(victim_pid);
                if (killed_cur)
                    scheduler_switch_to_next_process();
            }
        }
    } else if (frame.int_number == PIC2_OFFSET + (IRQ_MOUSE - 8u)) {
        mouse_isr();
    } else if (frame.int_number == PIC1_OFFSET + 5u && sb16_is_present()) {
        sb16_isr();
    } else if (rtl8139_is_present() && frame.int_number == (uint32_t)(PIC1_OFFSET + rtl8139_get_irq())) {
        rtl8139_isr();
    } else if (frame.int_number >= PIC1_OFFSET &&
               frame.int_number < PIC2_OFFSET + 8) {
        pic_ack((uint8_t)(frame.int_number - PIC1_OFFSET));
    } else if (frame.int_number == 0x30) {
        if ((frame.int_stack.cs & 3u) == 3u) {
            if (frame.cpu.general.eax == SYS_YIELD &&
                process_get_current_running_pcb_pointer() != NULL) {
                uint32_t ready_cnt = 0;
                for (uint32_t i = 0; i < PROCESS_COUNT_MAX; ++i) {
                    if (_process_list[i].metadata.state == PROCESS_STATE_READY) ++ready_cnt;
                }
                if (ready_cnt == 0) {
                    /* No other runnable process: sleep until next IRQ and return cleanly! */
                    __asm__ volatile("sti; hlt; cli" : : : "memory");
                    return 0;
                }
                struct Context ctx = {
                    .cpu = frame.cpu,
                    .eip = frame.int_stack.eip,
                    .eflags = frame.int_stack.eflags,
                    .page_directory_virtual_addr = paging_get_current_page_directory_addr(),
                };
                ctx.cpu.general.eax = 0;
                scheduler_save_context_to_current_running_pcb(ctx);
                scheduler_switch_to_next_process();
            }
            if (frame.cpu.general.eax == SYS_EXIT) {
                process_exit_current((int32_t)frame.cpu.general.ebx);
                scheduler_switch_to_next_process();
            }
            if (frame.cpu.general.eax == SYS_WAITPID) {
                struct ProcessControlBlock *cur = process_get_current_running_pcb_pointer();
                uint32_t child_pid = frame.cpu.general.ebx;
                int32_t *status_ptr = (int32_t *)(uintptr_t)frame.cpu.general.ecx;
                struct UserPipeCapture *cap_ptr = (struct UserPipeCapture *)(uintptr_t)frame.cpu.general.edx;
                if (!cur) return (uint32_t)-1;
                if (status_ptr && !paging_user_buffer(status_ptr, sizeof(int32_t))) return (uint32_t)-1;
                if (cap_ptr && !paging_user_buffer(cap_ptr, sizeof(*cap_ptr))) return (uint32_t)-1;

                void *dst_buf = NULL;
                uint32_t dst_cap = 0;
                if (cap_ptr) {
                    dst_buf = cap_ptr->buf;
                    dst_cap = cap_ptr->capacity;
                    if (dst_cap > 0 && !paging_user_buffer(dst_buf, dst_cap)) return (uint32_t)-1;
                }

                int32_t status = 0;
                uint32_t out_len = 0;
                int32_t r = process_reap_zombie(child_pid, &status, dst_buf, dst_cap, &out_len);
                if (r == 0) {
                    if (status_ptr) *status_ptr = status;
                    if (cap_ptr) cap_ptr->out_len = out_len;
                    return 0;
                }
                if (r < 0) return (uint32_t)-1;

                /* Child still running: block parent and re-execute INT 0x30 on wakeup! */
                struct Context ctx = {
                    .cpu = frame.cpu,
                    .eip = frame.int_stack.eip - 2u, /* rewind past 2-byte `int $0x30` */
                    .eflags = frame.int_stack.eflags,
                    .page_directory_virtual_addr = paging_get_current_page_directory_addr(),
                };
                scheduler_save_context_to_current_running_pcb(ctx);
                cur->metadata.waiting_on_pid = child_pid;
                cur->metadata.state = PROCESS_STATE_BLOCKED;
                scheduler_switch_to_next_process();
            }
            return syscall_dispatch(frame.cpu.general.eax, frame.cpu.general.ebx,
                                    frame.cpu.general.ecx, frame.cpu.general.edx);
        }
        ++interrupt_test_count;
    } else if (frame.int_number == 14) {
        uint32_t address;
        __asm__ volatile("mov %%cr2, %0" : "=r"(address));
        if (paging_handle_page_fault(address, frame.int_stack.error_code))
            return frame.cpu.general.eax;
        handle_fatal_exception(&frame, "page fault (protection or unmapped)");
    } else if (frame.int_number < 32) {
        handle_fatal_exception(&frame, NULL);
    }
    return frame.cpu.general.eax;
}
