#include "header/driver/vga.h"
#include "header/driver/vbe.h"
#include "header/driver/framebuffer.h"
#include "header/cpu/portio.h"
#include "header/stdlib/string.h"

#define VGA_AC_INDEX      0x3C0
#define VGA_AC_WRITE      0x3C0
#define VGA_AC_READ       0x3C1
#define VGA_MISC_WRITE    0x3C2
#define VGA_SEQ_INDEX     0x3C4
#define VGA_SEQ_DATA      0x3C5
#define VGA_DAC_READ_IDX  0x3C7
#define VGA_DAC_WRITE_IDX 0x3C8
#define VGA_DAC_DATA      0x3C9
#define VGA_MISC_READ     0x3CC
#define VGA_GC_INDEX      0x3CE
#define VGA_GC_DATA       0x3CF
#define VGA_CRTC_INDEX    0x3D4
#define VGA_CRTC_DATA     0x3D5
#define VGA_INSTAT_READ   0x3DA

static const uint8_t mode13h_misc = 0x63u;
static const uint8_t mode13h_seq[5] = { 0x03u, 0x01u, 0x0Fu, 0x00u, 0x0Eu };
static const uint8_t mode13h_crtc[25] = {
    0x5Fu, 0x4Fu, 0x50u, 0x82u, 0x54u, 0x80u, 0xBFu, 0x1Fu,
    0x00u, 0x41u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u,
    0x9Cu, 0x0Eu, 0x8Fu, 0x28u, 0x40u, 0x96u, 0xB9u, 0xA3u,
    0xFFu
};
static const uint8_t mode13h_gc[9] = {
    0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x40u, 0x05u, 0x0Fu, 0xFFu
};
static const uint8_t mode13h_ac[21] = {
    0x00u, 0x01u, 0x02u, 0x03u, 0x04u, 0x05u, 0x06u, 0x07u,
    0x08u, 0x09u, 0x0Au, 0x0Bu, 0x0Cu, 0x0Du, 0x0Eu, 0x0Fu,
    0x41u, 0x00u, 0x0Fu, 0x00u, 0x00u
};

static bool gfx_active = false;
static uint32_t gfx_owner_pid = 0;
static bool text_hw_saved = false;

static uint8_t saved_misc;
static uint8_t saved_seq[5];
static uint8_t saved_crtc[25];
static uint8_t saved_gc[9];
static uint8_t saved_ac[21];
static uint8_t saved_dac[VGA_PALETTE_SIZE];
static uint8_t saved_vga_font[8192];
static uint16_t saved_text_vram[FRAMEBUFFER_WIDTH * FRAMEBUFFER_HEIGHT];
static uint8_t saved_cursor_hi;
static uint8_t saved_cursor_lo;

static uint32_t vga_irq_save(void) {
    uint32_t flags;
    __asm__ volatile("pushfl; popl %0; cli" : "=r"(flags) : : "memory");
    return flags;
}

static void vga_irq_restore(uint32_t flags) {
    __asm__ volatile("pushl %0; popfl" : : "r"(flags) : "memory", "cc");
}

static uint8_t read_seq(uint8_t idx) { out(VGA_SEQ_INDEX, idx); return in(VGA_SEQ_DATA); }
static void write_seq(uint8_t idx, uint8_t val) { out(VGA_SEQ_INDEX, idx); out(VGA_SEQ_DATA, val); }
static uint8_t read_crtc(uint8_t idx) { out(VGA_CRTC_INDEX, idx); return in(VGA_CRTC_DATA); }
static void write_crtc(uint8_t idx, uint8_t val) { out(VGA_CRTC_INDEX, idx); out(VGA_CRTC_DATA, val); }
static uint8_t read_gc(uint8_t idx) { out(VGA_GC_INDEX, idx); return in(VGA_GC_DATA); }
static void write_gc(uint8_t idx, uint8_t val) { out(VGA_GC_INDEX, idx); out(VGA_GC_DATA, val); }

/*
 * Programs all five standard VGA hardware register banks (Misc Output, Sequencer,
 * CRTC, Graphics Controller, and Attribute Controller) in the required order.
 * Unlocks CRTC registers 0..7 first and re-enables video output (AC index 0x20)
 * at the end so mode switches between Mode 13h and text mode stay glitch-free.
 */
static void write_vga_registers(uint8_t misc, const uint8_t seq[5], const uint8_t crtc[25],
                                const uint8_t gc[9], const uint8_t ac[21]) {
    out(VGA_MISC_WRITE, misc);

    for (uint8_t i = 0; i < 5; ++i)
        write_seq(i, seq[i]);

    /* Unlock CRTC registers 0..7 (clear bit 7 of reg 0x11). */
    write_crtc(0x03u, (uint8_t)(crtc[0x03u] | 0x80u));
    write_crtc(0x11u, (uint8_t)(crtc[0x11u] & ~0x80u));
    for (uint8_t i = 0; i < 25; ++i) {
        uint8_t val = crtc[i];
        if (i == 0x03u) val |= 0x80u;
        if (i == 0x11u) val &= (uint8_t)~0x80u;
        write_crtc(i, val);
    }

    for (uint8_t i = 0; i < 9; ++i)
        write_gc(i, gc[i]);

    for (uint8_t i = 0; i < 21; ++i) {
        (void)in(VGA_INSTAT_READ);
        out(VGA_AC_INDEX, i);
        out(VGA_AC_WRITE, ac[i]);
    }
    (void)in(VGA_INSTAT_READ);
    out(VGA_AC_INDEX, 0x20u);
}

/*
 * Snapshots the BIOS 80x25 text-mode VGA state once before entering Mode 13h.
 * Reads all register banks, the 256-color DAC palette, and the 8 KiB 8x16 font
 * stored in VGA Plane 2 (then restores normal plane mapping) so exiting graphics
 * mode can reconstruct the original text console intact.
 */
static void save_bios_text_hardware(void) {
    saved_misc = in(VGA_MISC_READ);
    for (uint8_t i = 0; i < 5; ++i) saved_seq[i] = read_seq(i);
    for (uint8_t i = 0; i < 25; ++i) saved_crtc[i] = read_crtc(i);
    for (uint8_t i = 0; i < 9; ++i) saved_gc[i] = read_gc(i);
    for (uint8_t i = 0; i < 21; ++i) {
        (void)in(VGA_INSTAT_READ);
        out(VGA_AC_INDEX, i);
        saved_ac[i] = in(VGA_AC_READ);
    }
    (void)in(VGA_INSTAT_READ);
    out(VGA_AC_INDEX, 0x20u);

    out(VGA_DAC_READ_IDX, 0x00u);
    for (uint32_t i = 0; i < VGA_PALETTE_SIZE; ++i)
        saved_dac[i] = in(VGA_DAC_DATA);

    /* Save Plane 2 BIOS 8x16 text font before Mode 13h overwrites VGA memory. */
    write_seq(0x02u, 0x04u);
    write_seq(0x04u, 0x06u);
    write_gc(0x04u, 0x02u);
    write_gc(0x05u, 0x00u);
    write_gc(0x06u, 0x04u);
    memcpy(saved_vga_font, (const void *)VGA_GFX_MEMORY_OFFSET, sizeof(saved_vga_font));

    /* Restore plane mapping immediately. */
    write_seq(0x02u, saved_seq[2]);
    write_seq(0x04u, saved_seq[4]);
    write_gc(0x04u, saved_gc[4]);
    write_gc(0x05u, saved_gc[5]);
    write_gc(0x06u, saved_gc[6]);
    text_hw_saved = true;
}

static void load_dac_palette(const uint8_t *palette_rgb768) {
    out(VGA_DAC_WRITE_IDX, 0x00u);
    for (uint32_t i = 0; i < VGA_PALETTE_SIZE; ++i)
        out(VGA_DAC_DATA, palette_rgb768[i] & 0x3Fu);
}

bool vga_is_graphics_mode(void) {
    if (vbe_is_active()) return vbe_is_fullscreen();
    return gfx_active;
}

uint32_t vga_get_owner_pid(void) {
    if (vbe_is_active()) return vbe_fullscreen_owner();
    return gfx_owner_pid;
}

volatile uint16_t *vga_text_buffer_ptr(void) {
    return gfx_active ? (volatile uint16_t *)saved_text_vram
                      : (volatile uint16_t *)FRAMEBUFFER_MEMORY_OFFSET;
}

void vga_update_saved_cursor(uint16_t position) {
    saved_cursor_hi = (uint8_t)(position >> 8);
    saved_cursor_lo = (uint8_t)(position & 0xFFu);
}

/*
 * Grants exclusive fullscreen graphics access to `owner_pid` (delegating to VBE
 * when Bochs graphics is active). In legacy VGA fallback, saves the current text
 * VRAM and cursor under IRQ lock, reprograms VGA hardware into 320x200x256
 * Mode 13h, clears video memory, and loads the caller's optional palette.
 */
bool vga_enter_mode13h(uint32_t owner_pid, const uint8_t *palette_rgb768) {
    if (vbe_is_active()) return vbe_enter_fullscreen(owner_pid, palette_rgb768);
    if (owner_pid == 0) return false;
    uint32_t flags = vga_irq_save();
    if (gfx_active && gfx_owner_pid != owner_pid) {
        vga_irq_restore(flags);
        return false;
    }

    if (!gfx_active) {
        if (!text_hw_saved)
            save_bios_text_hardware();
        memcpy(saved_text_vram, (const void *)FRAMEBUFFER_MEMORY_OFFSET, sizeof(saved_text_vram));
        saved_cursor_hi = read_crtc(0x0Eu);
        saved_cursor_lo = read_crtc(0x0Fu);
        write_vga_registers(mode13h_misc, mode13h_seq, mode13h_crtc, mode13h_gc, mode13h_ac);
        memset((void *)VGA_GFX_MEMORY_OFFSET, 0, VGA_GFX_FRAME_SIZE);
    }

    if (palette_rgb768)
        load_dac_palette(palette_rgb768);

    gfx_active = true;
    gfx_owner_pid = owner_pid;
    vga_irq_restore(flags);
    return true;
}

/*
 * Leaves fullscreen graphics mode and restores the interactive terminal.
 * Delegates to `vbe_exit_fullscreen()` under VBE; on legacy VGA, replays the
 * saved text-mode registers, reloads the 8x16 BIOS font into Plane 2, restores
 * the DAC palette, and copies back the saved 80x25 screen and hardware cursor.
 */
void vga_exit_mode13h(void) {
    if (vbe_is_active()) { vbe_exit_fullscreen(); return; }
    uint32_t flags = vga_irq_save();
    if (!gfx_active || !text_hw_saved) {
        gfx_active = false;
        gfx_owner_pid = 0;
        vga_irq_restore(flags);
        return;
    }

    write_vga_registers(saved_misc, saved_seq, saved_crtc, saved_gc, saved_ac);

    /* Restore BIOS 8x16 font into VGA Plane 2. */
    write_seq(0x02u, 0x04u);
    write_seq(0x04u, 0x06u);
    write_gc(0x04u, 0x02u);
    write_gc(0x05u, 0x00u);
    write_gc(0x06u, 0x04u);
    memcpy((void *)VGA_GFX_MEMORY_OFFSET, saved_vga_font, sizeof(saved_vga_font));

    /* Restore text mode plane configuration and palette. */
    write_seq(0x02u, saved_seq[2]);
    write_seq(0x04u, saved_seq[4]);
    write_gc(0x04u, saved_gc[4]);
    write_gc(0x05u, saved_gc[5]);
    write_gc(0x06u, saved_gc[6]);
    load_dac_palette(saved_dac);

    /* Restore saved 80x25 text screen and hardware cursor. */
    memcpy((void *)FRAMEBUFFER_MEMORY_OFFSET, saved_text_vram, sizeof(saved_text_vram));
    write_crtc(0x0Eu, saved_cursor_hi);
    write_crtc(0x0Fu, saved_cursor_lo);

    gfx_active = false;
    gfx_owner_pid = 0;
    vga_irq_restore(flags);
}

bool vga_set_palette_mode13h(uint32_t caller_pid, const uint8_t *palette_rgb768) {
    if (vbe_is_active()) return vbe_set_palette(caller_pid, palette_rgb768);
    if (!gfx_active || gfx_owner_pid != caller_pid || !palette_rgb768)
        return false;
    uint32_t flags = vga_irq_save();
    load_dac_palette(palette_rgb768);
    vga_irq_restore(flags);
    return true;
}

bool vga_blit_mode13h(uint32_t caller_pid, const uint8_t *pixels) {
    if (vbe_is_active()) return vbe_blit_mode13h(caller_pid, pixels);
    if (!gfx_active || gfx_owner_pid != caller_pid || !pixels)
        return false;
    /* Fast 32-bit dword blit (16,000 dwords = 64,000 bytes) with zero PIO spin stutter. */
    void *dst = (void *)VGA_GFX_MEMORY_OFFSET;
    const void *src = pixels;
    uint32_t dwords = VGA_GFX_FRAME_SIZE / 4u;
    __asm__ volatile("cld; rep movsl" : "+D"(dst), "+S"(src), "+c"(dwords) : : "memory");
    return true;
}
