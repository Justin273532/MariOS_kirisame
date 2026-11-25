#include "header/driver/mouse.h"
#include "header/driver/vbe.h"
#include "header/cpu/portio.h"
#include "header/cpu/interrupt.h"

#define PS2_DATA_PORT   0x60u
#define PS2_STATUS_PORT 0x64u
#define PS2_CMD_PORT    0x64u

/* QEMU / VMware VMMouse Absolute Pointer Backdoor Protocol (port 0x5658) */
#define VMMOUSE_MAGIC                0x564D5868u
#define VMMOUSE_PORT                 0x5658u
#define VMMOUSE_VERSION_ID           0x3442554Au
#define VMPORT_CMD_GETVERSION        10u
#define VMMOUSE_CMD_ABSPOINTER_DATA  39u
#define VMMOUSE_CMD_ABSPOINTER_STATUS 40u
#define VMMOUSE_CMD_ABSPOINTER_COMMAND 41u

#define VMMOUSE_SUBCMD_DISABLE          0x000000F5u
#define VMMOUSE_SUBCMD_READ_ID          0x45414552u
#define VMMOUSE_SUBCMD_REQUEST_RELATIVE 0x4C455252u
#define VMMOUSE_SUBCMD_REQUEST_ABSOLUTE 0x53424152u

#define VMMOUSE_STATUS_ERROR            0xFFFF0000u
#define VMMOUSE_RELATIVE_PACKET         0x00010000u
#define VMMOUSE_LEFT_BUTTON             0x20u
#define VMMOUSE_RIGHT_BUTTON            0x10u
#define VMMOUSE_MIDDLE_BUTTON           0x08u

extern void compositor_handle_mouse(int32_t x, int32_t y, uint8_t buttons) __attribute__((weak));

static volatile int32_t mouse_x = 320;
static volatile int32_t mouse_y = 240;
static volatile int32_t mouse_wheel = 0;
static volatile uint8_t mouse_buttons = 0;
static volatile bool    mouse_present = false;
static volatile bool    mouse_has_wheel = false;
static volatile bool    vmmouse_active = false;
static uint8_t          mouse_cycle = 0;
static uint8_t          mouse_packet[4];

struct VMMouseRegs {
    uint32_t eax, ebx, ecx, edx;
};

/*
 * Invokes the QEMU/VMware VMMouse hypervisor backdoor via a single `inl` on
 * port `0x5658` with magic `0x564D5868` in EAX, argument in EBX, and command in
 * ECX. Captures the four modified output registers returned by the hypervisor.
 */
static inline void vmmouse_call(uint32_t cmd, uint32_t arg, struct VMMouseRegs *out_regs) {
    uint32_t a = VMMOUSE_MAGIC;
    uint32_t b = arg;
    uint32_t c = cmd;
    uint32_t d = VMMOUSE_PORT;
    __asm__ volatile(
        "inl %%dx, %%eax"
        : "+a"(a), "+b"(b), "+c"(c), "+d"(d)
        :
        : "memory"
    );
    if (out_regs) {
        out_regs->eax = a;
        out_regs->ebx = b;
        out_regs->ecx = c;
        out_regs->edx = d;
    }
}

/*
 * Probes the VMware/QEMU vmport backdoor to upgrade the PS/2 mouse to seamless
 * absolute pointer mode. Verifies the backdoor magic and VMMouse version ID,
 * then issues `REQUEST_ABSOLUTE` so host cursor positions map 1:1 to guest pixels.
 */
static bool vmmouse_enable_absolute(void) {
    struct VMMouseRegs r;
    /* 1. Verify QEMU/VMware vmport backdoor presence */
    vmmouse_call(VMPORT_CMD_GETVERSION, 0u, &r);
    if (r.ebx != VMMOUSE_MAGIC)
        return false;

    /* 2. Reset/enable vmmouse and query version ID */
    vmmouse_call(VMMOUSE_CMD_ABSPOINTER_COMMAND, VMMOUSE_SUBCMD_READ_ID, NULL);
    vmmouse_call(VMMOUSE_CMD_ABSPOINTER_STATUS, 0u, &r);
    if (r.eax == VMMOUSE_STATUS_ERROR || (r.eax & 0xFFFFu) == 0u)
        return false;

    vmmouse_call(VMMOUSE_CMD_ABSPOINTER_DATA, 1u, &r);
    if (r.eax != VMMOUSE_VERSION_ID)
        return false;

    /* 3. Switch QEMU to seamless 1:1 absolute pointer mode (synced with real host mouse!) */
    vmmouse_call(VMMOUSE_CMD_ABSPOINTER_COMMAND, VMMOUSE_SUBCMD_REQUEST_ABSOLUTE, NULL);
    return true;
}

static bool ps2_wait_write(void) {
    for (uint32_t i = 0; i < 100000u; ++i) {
        if ((in(PS2_STATUS_PORT) & 0x02u) == 0) return true;
    }
    return false;
}

static bool ps2_wait_read(void) {
    for (uint32_t i = 0; i < 100000u; ++i) {
        if ((in(PS2_STATUS_PORT) & 0x01u) != 0) return true;
    }
    return false;
}

static void ps2_flush_buffer(void) {
    for (uint32_t i = 0; i < 64u; ++i) {
        if ((in(PS2_STATUS_PORT) & 0x01u) == 0) break;
        (void)in(PS2_DATA_PORT);
    }
}

static void mouse_write(uint8_t data) {
    (void)ps2_wait_write();
    out(PS2_CMD_PORT, 0xD4u);
    (void)ps2_wait_write();
    out(PS2_DATA_PORT, data);
}

static uint8_t mouse_read_byte(void) {
    if (!ps2_wait_read()) return 0;
    return in(PS2_DATA_PORT);
}

static void mouse_set_sample_rate(uint8_t rate) {
    mouse_write(0xF3u);
    (void)mouse_read_byte();
    mouse_write(rate);
    (void)mouse_read_byte();
}

static void mouse_apply_state(int32_t nx, int32_t ny, uint8_t buttons) {
    if (nx < 0) nx = 0;
    if (ny < 0) ny = 0;
    if (nx >= (int32_t)VBE_WIDTH) nx = (int32_t)VBE_WIDTH - 1;
    if (ny >= (int32_t)VBE_HEIGHT) ny = (int32_t)VBE_HEIGHT - 1;

    bool changed = (nx != mouse_x) || (ny != mouse_y) || (buttons != mouse_buttons);
    mouse_x = nx;
    mouse_y = ny;
    mouse_buttons = buttons;

    if (!changed) return;

    /* Update cursor coordinates first so compositor redraws draw the cursor at the new position */
    if (vbe_is_active())
        vbe_set_mouse_cursor(nx, ny, true);
    if (compositor_handle_mouse)
        compositor_handle_mouse(nx, ny, buttons);
}

/*
 * mouse_init: Initializes the PS/2 auxiliary mouse port, enables IRQ12 in the
 * 8042 controller config, performs the IntelliMouse (200/100/80) knock sequence
 * for scroll-wheel support, and upgrades to QEMU/VMware VMMouse absolute mode
 * (port 0x5658) when available for 1:1 host-guest cursor sync.
 */
void mouse_init(void) {
    uint32_t flags;
    __asm__ volatile("pushfl; popl %0; cli" : "=r"(flags) : : "memory");

    ps2_flush_buffer();

    /* Enable auxiliary PS/2 mouse port */
    (void)ps2_wait_write();
    out(PS2_CMD_PORT, 0xA8u);

    /* Enable IRQ12 in controller configuration byte */
    (void)ps2_wait_write();
    out(PS2_CMD_PORT, 0x20u);
    uint8_t status = ps2_wait_read() ? in(PS2_DATA_PORT) : 0;
    status |= 0x02u;           /* Enable IRQ12 */
    status &= (uint8_t)~0x20u; /* Enable mouse clock */
    (void)ps2_wait_write();
    out(PS2_CMD_PORT, 0x60u);
    (void)ps2_wait_write();
    out(PS2_DATA_PORT, status);

    /* Set defaults */
    mouse_write(0xF6u);
    (void)mouse_read_byte();

    /* Microsoft IntelliMouse knock sequence (200, 100, 80) to enable scroll wheel (4-byte packets) */
    mouse_set_sample_rate(200u);
    mouse_set_sample_rate(100u);
    mouse_set_sample_rate(80u);
    mouse_write(0xF2u); /* Get Device ID */
    (void)mouse_read_byte(); /* ACK 0xFA */
    uint8_t dev_id = mouse_read_byte();
    mouse_has_wheel = (dev_id == 3u || dev_id == 4u);

    /* Enable packet streaming (also required for vmmouse IRQ12 notifications!) */
    mouse_write(0xF4u);
    uint8_t ack = mouse_read_byte();

    /* Upgrade to QEMU/VMware VMMouse absolute pointer when available for 1:1 host sync! */
    vmmouse_active = vmmouse_enable_absolute();
    if (vmmouse_active)
        mouse_has_wheel = true;

    ps2_flush_buffer();

    mouse_cycle = 0;
    mouse_x = (int32_t)(VBE_WIDTH / 2u);
    mouse_y = (int32_t)(VBE_HEIGHT / 2u);
    mouse_wheel = 0;
    mouse_buttons = 0;
    mouse_present = vmmouse_active || (ack == 0xFAu);

    /* Unmask cascade IRQ2 on PIC1 and IRQ12 (bit 4) on PIC2 */
    out(PIC1_DATA, in(PIC1_DATA) & ~(1u << IRQ_CASCADE));
    out(PIC2_DATA, in(PIC2_DATA) & ~(1u << (IRQ_MOUSE - 8u)));

    if (vbe_is_active())
        vbe_set_mouse_cursor(mouse_x, mouse_y, true);

    __asm__ volatile("pushl %0; popfl" : : "r"(flags) : "memory", "cc");
}

/*
 * handle_vmmouse_irq: Drains the VMMouse hypervisor event queue via port 0x5658,
 * scales [0..65535] absolute coordinates onto 640x480 pixels, extracts buttons
 * and scroll delta, and notifies the VBE cursor + window compositor.
 */
static void handle_vmmouse_irq(void) {
    /* Drain dummy PS/2 AUX trigger bytes */
    while ((in(PS2_STATUS_PORT) & 0x21u) == 0x21u)
        (void)in(PS2_DATA_PORT);

    int32_t nx = mouse_x;
    int32_t ny = mouse_y;
    uint8_t btns = mouse_buttons;
    bool got_event = false;

    for (uint32_t iter = 0; iter < 32u; ++iter) {
        struct VMMouseRegs st;
        vmmouse_call(VMMOUSE_CMD_ABSPOINTER_STATUS, 0u, &st);
        if (st.eax == VMMOUSE_STATUS_ERROR) {
            /* Hypervisor reset vmmouse queue; re-enable cleanly */
            vmmouse_active = vmmouse_enable_absolute();
            break;
        }
        uint32_t avail = st.eax & 0xFFFFu;
        if (avail < 4u) break;

        struct VMMouseRegs pkt;
        vmmouse_call(VMMOUSE_CMD_ABSPOINTER_DATA, 4u, &pkt);

        uint32_t pflags = pkt.eax;
        btns = 0;
        if (pflags & VMMOUSE_LEFT_BUTTON)   btns |= 0x01u;
        if (pflags & VMMOUSE_RIGHT_BUTTON)  btns |= 0x02u;
        if (pflags & VMMOUSE_MIDDLE_BUTTON) btns |= 0x04u;

        if (pflags & VMMOUSE_RELATIVE_PACKET) {
            nx += (int32_t)pkt.ebx;
            ny += (int32_t)pkt.ecx;
        } else {
            /* Absolute coordinates in [0..65535] -> exact 1:1 pixel mapping onto 640x480!
             * X: 0=left .. 65535=right; Y: 0=top .. 65535=bottom (non-inverted!). */
            nx = (int32_t)(((uint32_t)(pkt.ebx & 0xFFFFu) * VBE_WIDTH) >> 16);
            ny = (int32_t)(((uint32_t)(pkt.ecx & 0xFFFFu) * VBE_HEIGHT) >> 16);
        }

        int8_t dz = (int8_t)(pkt.edx & 0xFFu);
        if (dz != 0 && dz >= -16 && dz <= 16)
            mouse_wheel += (int32_t)dz;

        if (btns != mouse_buttons) {
            /* Dispatch button transitions immediately so rapid clicks are never coalesced away! */
            mouse_apply_state(nx, ny, btns);
            got_event = false;
        } else {
            got_event = true;
        }
    }

    if (got_event)
        mouse_apply_state(nx, ny, btns);
}

/*
 * IRQ12 hardware interrupt handler for mouse input. Delegates to the VMMouse
 * absolute-pointer queue when active; otherwise drains PS/2 AUX bytes, assembles
 * 3- or 4-byte IntelliMouse packets with 9-bit sign-extended deltas and scroll
 * wheel counts, updates the VBE cursor/compositor, and acknowledges PIC IRQ12.
 */
void mouse_isr(void) {
    if (vmmouse_active) {
        handle_vmmouse_irq();
        pic_ack(IRQ_MOUSE);
        return;
    }

    /* Standard PS/2 IntelliMouse fallback (with proper 9-bit two's-complement sign extension!) */
    uint8_t pkt_len = mouse_has_wheel ? 4u : 3u;
    int32_t nx = mouse_x;
    int32_t ny = mouse_y;
    uint8_t btns = mouse_buttons;
    bool got_packet = false;

    for (uint32_t guard = 0; guard < 32u; ++guard) {
        uint8_t st = in(PS2_STATUS_PORT);
        if ((st & 0x21u) != 0x21u) break;
        uint8_t byte = in(PS2_DATA_PORT);

        if (mouse_cycle == 0) {
            /* Bit 3 of byte 0 must always be 1 in standard PS/2 mouse packets */
            if ((byte & 0x08u) == 0) continue;
            mouse_packet[0] = byte;
            mouse_cycle = 1;
        } else {
            mouse_packet[mouse_cycle++] = byte;
            if (mouse_cycle >= pkt_len) {
                mouse_cycle = 0;
                uint8_t pflags = mouse_packet[0];
                if ((pflags & 0xC0u) == 0) {
                    /* Proper PS/2 9-bit signed delta decoding (prevents fast-move inversion!) */
                    int32_t dx = (int32_t)mouse_packet[1] - ((pflags & 0x10u) ? 256 : 0);
                    int32_t dy = (int32_t)mouse_packet[2] - ((pflags & 0x20u) ? 256 : 0);
                    nx += dx;
                    ny -= dy; /* PS/2 +Y is upward; screen +Y is downward (non-inverted!) */
                    if (nx < 0) nx = 0;
                    if (ny < 0) ny = 0;
                    if (nx >= (int32_t)VBE_WIDTH) nx = (int32_t)VBE_WIDTH - 1;
                    if (ny >= (int32_t)VBE_HEIGHT) ny = (int32_t)VBE_HEIGHT - 1;
                    btns = pflags & 0x07u;

                    if (mouse_has_wheel) {
                        int8_t dz = (int8_t)mouse_packet[3];
                        if (dz >= -8 && dz <= 8 && dz != 0)
                            mouse_wheel += (int32_t)dz;
                    }
                    if (btns != mouse_buttons) {
                        mouse_apply_state(nx, ny, btns);
                        got_packet = false;
                    } else {
                        got_packet = true;
                    }
                }
            }
        }
    }

    if (got_packet)
        mouse_apply_state(nx, ny, btns);

    pic_ack(IRQ_MOUSE);
}

void mouse_get_state(struct MouseState *out) {
    if (!out) return;
    out->x = mouse_x;
    out->y = mouse_y;
    out->wheel = mouse_wheel;
    out->buttons = mouse_buttons;
    out->present = mouse_present;
    out->has_wheel = mouse_has_wheel;
}
