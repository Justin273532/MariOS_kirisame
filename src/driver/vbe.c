#include "header/driver/vbe.h"
#include "header/driver/pci.h"
#include "header/driver/framebuffer.h"
#include "header/driver/keyboard.h"
#include "header/driver/cmos.h"
#include "header/cpu/portio.h"
#include "header/cpu/interrupt.h"
#include "header/memory/paging.h"
#include "header/memory/kheap.h"
#include "header/filesystem/marifs.h"
#include "header/stdlib/string.h"

/* Bochs Graphics Adapter (BGA) VBE I/O registers */
#define VBE_DISPI_IOPORT_INDEX 0x01CEu
#define VBE_DISPI_IOPORT_DATA  0x01CFu
#define VBE_DISPI_INDEX_ID     0u
#define VBE_DISPI_INDEX_XRES   1u
#define VBE_DISPI_INDEX_YRES   2u
#define VBE_DISPI_INDEX_BPP    3u
#define VBE_DISPI_INDEX_ENABLE 4u
#define VBE_DISPI_DISABLED     0x00u
#define VBE_DISPI_ENABLED      0x01u
#define VBE_DISPI_LFB_ENABLED  0x40u
#define VBE_DISPI_NOCLEARMEM   0x80u

#define VGA_SEQ_INDEX 0x3C4u
#define VGA_SEQ_DATA  0x3C5u
#define VGA_GC_INDEX  0x3CEu
#define VGA_GC_DATA   0x3CFu

static bool      vbe_active = false;
static volatile uint32_t *vbe_lfb = NULL;
static uint32_t *vbe_back = NULL;
static uint32_t *vbe_wall = NULL;
static uint8_t   vbe_font[256][16];
static bool      vbe_font_loaded = false;

static uint16_t  term_cells[VBE_TERM_ROWS * VBE_TERM_COLS];
static uint8_t   term_cur_row = 0;
static uint8_t   term_cur_col = 0;

struct VbeTermOverlay {
    bool    active;
    uint8_t row;
    uint8_t col;
    uint8_t len;
    uint8_t fg;
    uint8_t bg;
    char    text[VBE_TERM_COLS];
};
static struct VbeTermOverlay term_overlay;

/* Full-color kernel scrollback ring buffer (512 lines x 80 colored cells = 80 KiB in kheap) */
#define VBE_SCROLLBACK_MAX 512u
static uint16_t *scrollback_ring = NULL;
static uint32_t  scrollback_head = 0;  /* next write index */
static uint32_t  scrollback_count = 0; /* total saved lines (0..512) */
static int32_t   scroll_view_offset = 0; /* 0 = live screen, >0 = lines scrolled up */

/* Fullscreen mode state */
static bool      fs_active = false;
static uint32_t  fs_owner_pid = 0;
static uint32_t  fs_palette32[256];
static bool      fs_cinema_chrome_drawn = false;

/* Mouse cursor state */
static int32_t   mouse_cur_x = 320;
static int32_t   mouse_cur_y = 240;
static bool      mouse_cur_visible = false;

/* Hook called after terminal/background updates if compositor has windows */
extern void compositor_composite_on_vbe(void) __attribute__((weak));
extern void compositor_composite_rect(int32_t rx, int32_t ry, int32_t rw, int32_t rh) __attribute__((weak));
extern uint32_t compositor_window_count(void) __attribute__((weak));

static const uint32_t ega_palette[16] = {
    0x00101424u, /* 0: Black / Deep Navy */
    0x002B5EA8u, /* 1: Blue */
    0x002DB86Au, /* 2: Green */
    0x002EC4D6u, /* 3: Cyan */
    0x00D94352u, /* 4: Red */
    0x00B85CE6u, /* 5: Magenta */
    0x00D99B26u, /* 6: Brown / Gold */
    0x00D0D6E4u, /* 7: Light Gray */
    0x005C647Cu, /* 8: Dark Gray */
    0x0066B2FFu, /* 9: Light Blue (WSL dir color) */
    0x005CF29Du, /* 10: Light Green (WSL user@host) */
    0x006EF0FFu, /* 11: Light Cyan */
    0x00FF6B7Bu, /* 12: Light Red */
    0x00F285FFu, /* 13: Light Magenta */
    0x00FFE066u, /* 14: Yellow (Marisa gold!) */
    0x00F8FAFFu, /* 15: White */
};

uint32_t vbe_ega_to_rgb32(uint8_t ega_color) {
    return ega_palette[ega_color & 0x0Fu];
}

static void bga_write(uint16_t idx, uint16_t val) {
    out16(VBE_DISPI_IOPORT_INDEX, idx);
    out16(VBE_DISPI_IOPORT_DATA, val);
}

static uint16_t bga_read(uint16_t idx) {
    out16(VBE_DISPI_IOPORT_INDEX, idx);
    return in16(VBE_DISPI_IOPORT_DATA);
}

/*
 * Extracts the authentic 256-character IBM VGA 8x16 bitmap font from VGA memory
 * Plane 2 before switching out of text mode. Temporarily remaps sequencer and
 * graphics controller registers to expose plane 2 at 0xC00A0000, copies the 16
 * glyph rows per character into `vbe_font`, and restores the original VGA state.
 */
static void capture_bios_font_8x16(void) {
    if (vbe_font_loaded) return;
    /* Read authentic IBM VGA 8x16 bitmap font from VGA Plane 2 before switching to VBE */
    out(VGA_SEQ_INDEX, 0x02u); uint8_t s2 = in(VGA_SEQ_DATA);
    out(VGA_SEQ_INDEX, 0x04u); uint8_t s4 = in(VGA_SEQ_DATA);
    out(VGA_GC_INDEX,  0x04u); uint8_t g4 = in(VGA_GC_DATA);
    out(VGA_GC_INDEX,  0x05u); uint8_t g5 = in(VGA_GC_DATA);
    out(VGA_GC_INDEX,  0x06u); uint8_t g6 = in(VGA_GC_DATA);

    out(VGA_SEQ_INDEX, 0x02u); out(VGA_SEQ_DATA, 0x04u);
    out(VGA_SEQ_INDEX, 0x04u); out(VGA_SEQ_DATA, 0x06u);
    out(VGA_GC_INDEX,  0x04u); out(VGA_GC_DATA,  0x02u);
    out(VGA_GC_INDEX,  0x05u); out(VGA_GC_DATA,  0x00u);
    out(VGA_GC_INDEX,  0x06u); out(VGA_GC_DATA,  0x04u);

    const volatile uint8_t *plane2 = (const volatile uint8_t *)0xC00A0000u;
    for (uint32_t ch = 0; ch < 256u; ++ch) {
        for (uint32_t row = 0; row < 16u; ++row)
            vbe_font[ch][row] = plane2[ch * 32u + row];
    }

    out(VGA_SEQ_INDEX, 0x02u); out(VGA_SEQ_DATA, s2);
    out(VGA_SEQ_INDEX, 0x04u); out(VGA_SEQ_DATA, s4);
    out(VGA_GC_INDEX,  0x04u); out(VGA_GC_DATA,  g4);
    out(VGA_GC_INDEX,  0x05u); out(VGA_GC_DATA,  g5);
    out(VGA_GC_INDEX,  0x06u); out(VGA_GC_DATA,  g6);
    vbe_font_loaded = true;
}

static inline uint32_t alpha_blend(uint32_t dst, uint32_t src, uint8_t a) {
    uint32_t inv = 255u - a;
    uint32_t r = (((src >> 16) & 0xFFu) * a + ((dst >> 16) & 0xFFu) * inv) >> 8;
    uint32_t g = (((src >> 8) & 0xFFu) * a + ((dst >> 8) & 0xFFu) * inv) >> 8;
    uint32_t b = ((src & 0xFFu) * a + (dst & 0xFFu) * inv) >> 8;
    return (r << 16) | (g << 8) | b;
}

void vbe_generate_default_wallpaper(void) {
    if (!vbe_wall) return;
    /* Built-in fallback starry Gensokyo Kirisame night sky with golden aurora */
    for (uint32_t y = 0; y < VBE_HEIGHT; ++y) {
        uint32_t r = 10u + (y * 22u) / VBE_HEIGHT;
        uint32_t g = 14u + (y * 20u) / VBE_HEIGHT;
        uint32_t b = 34u + (y * 42u) / VBE_HEIGHT;
        uint32_t col = (r << 16) | (g << 8) | b;
        uint32_t *row = vbe_wall + y * VBE_WIDTH;
        for (uint32_t x = 0; x < VBE_WIDTH; ++x)
            row[x] = col;
    }
    /* Crisp twinkling stars */
    uint32_t seed = 0x4D415249u;
    for (uint32_t i = 0; i < 90u; ++i) {
        seed = seed * 1103515245u + 12345u;
        uint32_t sx = (seed >> 16) % (VBE_WIDTH - 4u) + 2u;
        seed = seed * 1103515245u + 12345u;
        uint32_t sy = (seed >> 16) % (VBE_TASKBAR_Y - 4u) + 2u;
        uint32_t scol = (i % 3u == 0u) ? 0x00FFE888u : 0x00B8DCFFu;
        vbe_wall[sy * VBE_WIDTH + sx] = scol;
        if (i % 5u == 0u) {
            vbe_wall[sy * VBE_WIDTH + sx - 1u] = scol;
            vbe_wall[sy * VBE_WIDTH + sx + 1u] = scol;
            vbe_wall[(sy - 1u) * VBE_WIDTH + sx] = scol;
            vbe_wall[(sy + 1u) * VBE_WIDTH + sx] = scol;
        }
    }
}

bool vbe_load_wallpaper_rgb565(const uint16_t *rgb565_pixels, uint32_t pixel_count) {
    if (!vbe_wall || !rgb565_pixels || pixel_count < VBE_FRAME_PIXELS)
        return false;
    for (uint32_t i = 0; i < VBE_FRAME_PIXELS; ++i) {
        uint16_t p = rgb565_pixels[i];
        uint32_t r = ((uint32_t)(p >> 11) & 0x1Fu) * 255u / 31u;
        uint32_t g = ((uint32_t)(p >> 5) & 0x3Fu) * 255u / 63u;
        uint32_t b = ((uint32_t)(p & 0x1Fu)) * 255u / 31u;
        vbe_wall[i] = (r << 16) | (g << 8) | b;
    }
    return true;
}

/*
 * Streams a 640x480 RGB565 wallpaper image from the root of MariFS into the
 * 32-bit `vbe_wall` buffer. Reads the file in 4096-pixel chunks via
 * `marifs_read_offset` and expands each 16-bit 5-6-5 pixel into 24-bit RGB
 * so no large temporary heap buffer is needed.
 */
bool vbe_load_wallpaper_from_fs(const char *name) {
    if (!vbe_active || !vbe_wall || !marifs_is_ready() || !name) return false;
    uint32_t nlen = 0;
    while (name[nlen] && nlen < 55u) ++nlen;
    if (!nlen) return false;
    struct MariFSRequest req = {
        .buf = NULL, .name = (char *)name, .name_len = (uint8_t)nlen,
        .parent_inode = MARIFS_ROOT_ID, .buffer_size = 0, .is_directory = false,
    };
    struct MariFSDirItem item;
    if (marifs_lookup(req, &item) != 0 || item.file_type != FS_FT_REG_FILE)
        return false;
    uint32_t expected = VBE_FRAME_PIXELS * 2u;
    if (item.size < expected) return false;

    static uint16_t chunk[4096u];
    uint32_t done = 0;
    while (done < VBE_FRAME_PIXELS) {
        uint32_t take = VBE_FRAME_PIXELS - done;
        if (take > 4096u) take = 4096u;
        int32_t got = marifs_read_offset(item.inode, done * 2u, chunk, take * 2u);
        if (got != (int32_t)(take * 2u))
            return false;
        for (uint32_t i = 0; i < take; ++i) {
            uint16_t p = chunk[i];
            uint32_t r = ((uint32_t)(p >> 11) & 0x1Fu) * 255u / 31u;
            uint32_t g = ((uint32_t)(p >> 5) & 0x3Fu) * 255u / 63u;
            uint32_t b = ((uint32_t)(p & 0x1Fu)) * 255u / 31u;
            vbe_wall[done + i] = (r << 16) | (g << 8) | b;
        }
        done += take;
    }
    return true;
}

/*
 * Initializes the Bochs Graphics Adapter (VBE) at 640x480x32bpp linear mode.
 * Captures the BIOS 8x16 font, locates the PCI LFB BAR, allocates kernel-RAM
 * backbuffer and wallpaper buffers plus the scrollback ring, maps the LFB into
 * MMIO space, programs BGA registers, and presents the initial desktop frame.
 */
bool vbe_init(void) {
    if (vbe_active) return true;
    capture_bios_font_8x16();

    uint16_t bga_id = bga_read(VBE_DISPI_INDEX_ID);
    if (bga_id < 0xB0C0u || bga_id > 0xB0CFu)
        return false;

    struct PCIDevice vga_dev;
    uint32_t lfb_phys = 0xE0000000u;
    if (pci_find_device(0x1234u, 0x1111u, &vga_dev) && (vga_dev.bar0 & 0xFFFFFFF0u) != 0)
        lfb_phys = vga_dev.bar0 & 0xFFFFFFF0u;

    uint32_t frames_per_buf = (VBE_FRAME_BYTES + PAGE_FRAME_SIZE - 1u) / PAGE_FRAME_SIZE;
    if (page_manager_state.free_page_frame_count < frames_per_buf * 2u + 512u)
        return false;

    vbe_back = (uint32_t *)paging_alloc_kernel_frames(frames_per_buf);
    if (!vbe_back)
        return false;
    vbe_wall = (uint32_t *)paging_alloc_kernel_frames(frames_per_buf);
    if (!vbe_wall) {
        paging_free_kernel_frames(vbe_back, frames_per_buf);
        vbe_back = NULL;
        return false;
    }

    vbe_lfb = (volatile uint32_t *)paging_map_mmio(lfb_phys, VBE_FRAME_BYTES);
    if (!vbe_lfb) {
        paging_free_kernel_frames(vbe_wall, frames_per_buf);
        paging_free_kernel_frames(vbe_back, frames_per_buf);
        vbe_wall = NULL;
        vbe_back = NULL;
        return false;
    }

    bga_write(VBE_DISPI_INDEX_ENABLE, VBE_DISPI_DISABLED);
    bga_write(VBE_DISPI_INDEX_XRES, VBE_WIDTH);
    bga_write(VBE_DISPI_INDEX_YRES, VBE_HEIGHT);
    bga_write(VBE_DISPI_INDEX_BPP, VBE_BPP);
    bga_write(VBE_DISPI_INDEX_ENABLE, VBE_DISPI_ENABLED | VBE_DISPI_LFB_ENABLED);

    vbe_active = true;
    scrollback_ring = (uint16_t *)kzalloc(VBE_SCROLLBACK_MAX * VBE_TERM_COLS * sizeof(uint16_t));
    scrollback_head = 0;
    scrollback_count = 0;
    scroll_view_offset = 0;
    memset(&term_overlay, 0, sizeof(term_overlay));
    vbe_generate_default_wallpaper();
    for (uint32_t i = 0; i < VBE_TERM_ROWS * VBE_TERM_COLS; ++i)
        term_cells[i] = 0x0F20u;
    term_cur_row = 0;
    term_cur_col = 0;

    memcpy(vbe_back, vbe_wall, VBE_FRAME_BYTES);
    vbe_draw_taskbar();
    vbe_present();
    return true;
}

bool vbe_is_active(void) { return vbe_active; }
uint32_t *vbe_get_backbuffer(void) { return vbe_back; }
uint32_t *vbe_get_wallpaper(void) { return vbe_wall; }

void vbe_put_pixel(int32_t x, int32_t y, uint32_t rgb) {
    if (!vbe_back || x < 0 || y < 0 || x >= (int32_t)VBE_WIDTH || y >= (int32_t)VBE_HEIGHT)
        return;
    vbe_back[(uint32_t)y * VBE_WIDTH + (uint32_t)x] = rgb;
}

void vbe_fill_rect(int32_t x, int32_t y, int32_t w, int32_t h, uint32_t rgb) {
    if (!vbe_back || w <= 0 || h <= 0) return;
    int32_t x0 = x < 0 ? 0 : x;
    int32_t y0 = y < 0 ? 0 : y;
    int32_t x1 = (x + w > (int32_t)VBE_WIDTH) ? (int32_t)VBE_WIDTH : (x + w);
    int32_t y1 = (y + h > (int32_t)VBE_HEIGHT) ? (int32_t)VBE_HEIGHT : (y + h);
    uint32_t span = (uint32_t)(x1 - x0);
    if (!span) return;
    for (int32_t row = y0; row < y1; ++row) {
        void *dst = vbe_back + (uint32_t)row * VBE_WIDTH + (uint32_t)x0;
        uint32_t cnt = span;
        __asm__ volatile("cld; rep stosl" : "+D"(dst), "+c"(cnt) : "a"(rgb) : "memory");
    }
}

void vbe_blend_rect(int32_t x, int32_t y, int32_t w, int32_t h, uint32_t rgb, uint8_t alpha) {
    if (!vbe_back || w <= 0 || h <= 0) return;
    int32_t x0 = x < 0 ? 0 : x;
    int32_t y0 = y < 0 ? 0 : y;
    int32_t x1 = (x + w > (int32_t)VBE_WIDTH) ? (int32_t)VBE_WIDTH : (x + w);
    int32_t y1 = (y + h > (int32_t)VBE_HEIGHT) ? (int32_t)VBE_HEIGHT : (y + h);
    for (int32_t row = y0; row < y1; ++row) {
        uint32_t *dst = vbe_back + (uint32_t)row * VBE_WIDTH + (uint32_t)x0;
        for (int32_t col = x0; col < x1; ++col) {
            *dst = alpha_blend(*dst, rgb, alpha);
            ++dst;
        }
    }
}

void vbe_draw_char(int32_t x, int32_t y, char c, uint32_t fg_rgb, uint32_t bg_rgb, bool transparent_bg) {
    if (!vbe_back || !vbe_font_loaded) return;
    const uint8_t *glyph = vbe_font[(uint8_t)c];
    for (int32_t row = 0; row < 16; ++row) {
        int32_t py = y + row;
        if (py < 0 || py >= (int32_t)VBE_HEIGHT) continue;
        uint8_t bits = glyph[row];
        uint32_t *dst = vbe_back + (uint32_t)py * VBE_WIDTH;
        for (int32_t col = 0; col < 8; ++col) {
            int32_t px = x + col;
            if (px < 0 || px >= (int32_t)VBE_WIDTH) continue;
            if (bits & (0x80u >> col)) {
                dst[px] = fg_rgb;
            } else if (!transparent_bg) {
                dst[px] = bg_rgb;
            }
        }
    }
}

void vbe_draw_char_clipped(int32_t x, int32_t y, char c, uint32_t fg_rgb,
                           int32_t cx0, int32_t cy0, int32_t cx1, int32_t cy1) {
    if (!vbe_back || !vbe_font_loaded) return;
    if (cx0 < 0) cx0 = 0;
    if (cy0 < 0) cy0 = 0;
    if (cx1 > (int32_t)VBE_WIDTH) cx1 = (int32_t)VBE_WIDTH;
    if (cy1 > (int32_t)VBE_HEIGHT) cy1 = (int32_t)VBE_HEIGHT;
    if (x >= cx1 || x + 8 <= cx0 || y >= cy1 || y + 16 <= cy0) return;
    const uint8_t *glyph = vbe_font[(uint8_t)c];
    for (int32_t row = 0; row < 16; ++row) {
        int32_t py = y + row;
        if (py < cy0 || py >= cy1) continue;
        uint8_t bits = glyph[row];
        uint32_t *dst = vbe_back + (uint32_t)py * VBE_WIDTH;
        for (int32_t col = 0; col < 8; ++col) {
            int32_t px = x + col;
            if (px < cx0 || px >= cx1) continue;
            if (bits & (0x80u >> col))
                dst[px] = fg_rgb;
        }
    }
}

void vbe_draw_text(int32_t x, int32_t y, const char *s, uint32_t fg_rgb, uint32_t bg_rgb, bool transparent_bg) {
    if (!s) return;
    while (*s) {
        vbe_draw_char(x, y, *s++, fg_rgb, bg_rgb, transparent_bg);
        x += 8;
    }
}

/* Crisp 12x16 arrow cursor sprite (1=white fill, 2=black outline, 0=transparent) */
static const uint8_t cursor_sprite[16][12] = {
    {2,0,0,0,0,0,0,0,0,0,0,0},
    {2,2,0,0,0,0,0,0,0,0,0,0},
    {2,1,2,0,0,0,0,0,0,0,0,0},
    {2,1,1,2,0,0,0,0,0,0,0,0},
    {2,1,1,1,2,0,0,0,0,0,0,0},
    {2,1,1,1,1,2,0,0,0,0,0,0},
    {2,1,1,1,1,1,2,0,0,0,0,0},
    {2,1,1,1,1,1,1,2,0,0,0,0},
    {2,1,1,1,1,1,1,1,2,0,0,0},
    {2,1,1,1,1,1,1,1,1,2,0,0},
    {2,1,1,1,1,1,2,2,2,2,2,0},
    {2,1,1,2,1,1,2,0,0,0,0,0},
    {2,1,2,0,2,1,1,2,0,0,0,0},
    {2,2,0,0,2,1,1,2,0,0,0,0},
    {0,0,0,0,0,2,1,1,2,0,0,0},
    {0,0,0,0,0,0,2,2,0,0,0,0},
};

void vbe_render_mouse_overlay(void) {
    if (!vbe_active || !vbe_lfb || !mouse_cur_visible || fs_active) return;
    for (int32_t r = 0; r < 16; ++r) {
        int32_t py = mouse_cur_y + r;
        if (py < 0 || py >= (int32_t)VBE_HEIGHT) continue;
        volatile uint32_t *dst = vbe_lfb + (uint32_t)py * VBE_WIDTH;
        for (int32_t c = 0; c < 12; ++c) {
            int32_t px = mouse_cur_x + c;
            if (px < 0 || px >= (int32_t)VBE_WIDTH) continue;
            uint8_t v = cursor_sprite[r][c];
            if (v == 1u) dst[px] = 0x00FFF0A8u; /* Marisa golden-white cursor */
            else if (v == 2u) dst[px] = 0x00101424u;
        }
    }
}

void vbe_present(void) {
    if (!vbe_active || !vbe_lfb || !vbe_back) return;
    void *dst = (void *)vbe_lfb;
    const void *src = vbe_back;
    uint32_t dwords = VBE_FRAME_PIXELS;
    __asm__ volatile("cld; rep movsl" : "+D"(dst), "+S"(src), "+c"(dwords) : : "memory");
    vbe_render_mouse_overlay();
}

void vbe_present_rect(int32_t x, int32_t y, int32_t w, int32_t h) {
    if (!vbe_active || !vbe_lfb || !vbe_back || w <= 0 || h <= 0) return;
    int32_t x0 = x < 0 ? 0 : x;
    int32_t y0 = y < 0 ? 0 : y;
    int32_t x1 = (x + w > (int32_t)VBE_WIDTH) ? (int32_t)VBE_WIDTH : (x + w);
    int32_t y1 = (y + h > (int32_t)VBE_HEIGHT) ? (int32_t)VBE_HEIGHT : (y + h);
    uint32_t span = (uint32_t)(x1 - x0);
    for (int32_t row = y0; row < y1; ++row) {
        void *dst = (void *)(vbe_lfb + (uint32_t)row * VBE_WIDTH + (uint32_t)x0);
        const void *src = vbe_back + (uint32_t)row * VBE_WIDTH + (uint32_t)x0;
        uint32_t cnt = span;
        __asm__ volatile("cld; rep movsl" : "+D"(dst), "+S"(src), "+c"(cnt) : : "memory");
    }
    if (mouse_cur_visible && !fs_active) {
        if (mouse_cur_x < x1 && mouse_cur_x + 12 > x0 && mouse_cur_y < y1 && mouse_cur_y + 16 > y0)
            vbe_render_mouse_overlay();
    }
}

void vbe_set_mouse_cursor(int32_t x, int32_t y, bool visible) {
    if (!vbe_active) return;
    int32_t old_x = mouse_cur_x;
    int32_t old_y = mouse_cur_y;
    bool was_vis = mouse_cur_visible;
    mouse_cur_x = x;
    mouse_cur_y = y;
    mouse_cur_visible = visible;
    if (fs_active) return;
    if (was_vis) {
        /* Restore old cursor pixels directly from backbuffer */
        vbe_present_rect(old_x, old_y, 12, 16);
    }
    if (visible) {
        vbe_render_mouse_overlay();
    }
}

static uint16_t get_displayed_cell(uint8_t row, uint8_t col) {
    if (scroll_view_offset <= 0 || !scrollback_ring || scrollback_count == 0)
        return term_cells[(uint32_t)row * VBE_TERM_COLS + col];
    /* Virtual timeline: [0 .. scrollback_count-1] = history, [scrollback_count .. +27] = live term_cells */
    int32_t vrow = (int32_t)scrollback_count - scroll_view_offset + (int32_t)row;
    if (vrow < 0) return 0x0F20u;
    if (vrow < (int32_t)scrollback_count) {
        uint32_t oldest = (scrollback_head + VBE_SCROLLBACK_MAX - scrollback_count) % VBE_SCROLLBACK_MAX;
        uint32_t ring_idx = (oldest + (uint32_t)vrow) % VBE_SCROLLBACK_MAX;
        return scrollback_ring[ring_idx * VBE_TERM_COLS + col];
    }
    uint32_t live_r = (uint32_t)(vrow - (int32_t)scrollback_count);
    if (live_r < VBE_TERM_ROWS)
        return term_cells[live_r * VBE_TERM_COLS + col];
    return 0x0F20u;
}

/*
 * Renders one 8x16 terminal character cell onto the 32-bit VBE backbuffer.
 * Copies the underlying wallpaper (or alpha-blends a non-black cell background),
 * draws the glyph with a 1px dark drop shadow so text stays readable over artwork,
 * and paints the golden underline cursor when active at the live bottom view.
 */
static void render_glyph_cell(uint8_t row, uint8_t col, uint16_t cell, bool show_cursor) {
    if (!vbe_back || !vbe_wall || row >= VBE_TERM_ROWS || col >= VBE_TERM_COLS) return;
    char ch = (char)(cell & 0xFFu);
    uint8_t fg_idx = (uint8_t)((cell >> 8) & 0x0Fu);
    uint8_t bg_idx = (uint8_t)((cell >> 12) & 0x0Fu);
    uint32_t fg_rgb = ega_palette[fg_idx];
    uint32_t bg_rgb = ega_palette[bg_idx];
    int32_t px = (int32_t)col * 8;
    int32_t py = (int32_t)row * 16;

    /* Copy crisp wallpaper pixels for this 8x16 cell (translucent if bg==0!) */
    for (int32_t r = 0; r < 16; ++r) {
        uint32_t off = (uint32_t)(py + r) * VBE_WIDTH + (uint32_t)px;
        if (bg_idx == 0) {
            memcpy(vbe_back + off, vbe_wall + off, 8u * sizeof(uint32_t));
        } else {
            for (int32_t c = 0; c < 8; ++c)
                vbe_back[off + (uint32_t)c] = alpha_blend(vbe_wall[off + (uint32_t)c], bg_rgb, 200u);
        }
    }

    if (ch != ' ' && ch != '\0') {
        /* Crisp 1px drop shadow for effortless reading over anime artwork */
        vbe_draw_char(px + 1, py + 1, ch, 0x00080C18u, 0, true);
        vbe_draw_char(px, py, ch, fg_rgb, 0, true);
    }

    if (show_cursor && scroll_view_offset == 0) {
        /* Glowing golden Marisa underline cursor */
        vbe_fill_rect(px, py + 13, 8, 3, 0x00FFE066u);
    }
}

static void render_cell_to_backbuffer(uint8_t row, uint8_t col, bool show_cursor) {
    if (row >= VBE_TERM_ROWS || col >= VBE_TERM_COLS) return;
    render_glyph_cell(row, col, get_displayed_cell(row, col), show_cursor);
}

static void render_overlay_to_backbuffer(void) {
    if (!term_overlay.active || fs_active || scroll_view_offset != 0) return;
    for (uint8_t i = 0; i < term_overlay.len; ++i) {
        uint8_t cc = (uint8_t)(term_overlay.col + i);
        uint16_t cell = (uint16_t)(uint8_t)term_overlay.text[i] |
                        ((uint16_t)(term_overlay.fg & 0x0Fu) << 8) |
                        ((uint16_t)(term_overlay.bg & 0x0Fu) << 12);
        render_glyph_cell(term_overlay.row, cc, cell, false);
    }
}

static void render_overlay_if_hit(uint8_t row, uint8_t col) {
    if (!term_overlay.active || fs_active || scroll_view_offset != 0) return;
    if (row == term_overlay.row && col >= term_overlay.col && col < term_overlay.col + term_overlay.len) {
        uint8_t idx = (uint8_t)(col - term_overlay.col);
        uint16_t cell = (uint16_t)(uint8_t)term_overlay.text[idx] |
                        ((uint16_t)(term_overlay.fg & 0x0Fu) << 8) |
                        ((uint16_t)(term_overlay.bg & 0x0Fu) << 12);
        render_glyph_cell(row, col, cell, false);
    }
}

void vbe_draw_taskbar(void) {
    if (!vbe_active || !vbe_back || fs_active) return;
    /* Frosted dark midnight-gold taskbar at bottom y=448..479 */
    for (uint32_t y = VBE_TASKBAR_Y; y < VBE_HEIGHT; ++y) {
        uint32_t *dst = vbe_back + y * VBE_WIDTH;
        const uint32_t *src = vbe_wall + y * VBE_WIDTH;
        for (uint32_t x = 0; x < VBE_WIDTH; ++x)
            dst[x] = alpha_blend(src[x], 0x0010162Cu, 220u);
    }
    /* Golden top accent line */
    vbe_fill_rect(0, (int32_t)VBE_TASKBAR_Y, (int32_t)VBE_WIDTH, 2, 0x00FFE066u);
    /* Left badge */
    vbe_fill_rect(6, (int32_t)VBE_TASKBAR_Y + 5, 148, 22, 0x00263258u);
    vbe_draw_text(12, (int32_t)VBE_TASKBAR_Y + 8, "* MariOS_kirisame", 0x00FFE066u, 0, true);
    /* Middle status / scrollback indicator */
    if (scroll_view_offset > 0) {
        vbe_fill_rect(164, (int32_t)VBE_TASKBAR_Y + 5, 382, 22, 0x001E4480u);
        vbe_draw_text(172, (int32_t)VBE_TASKBAR_Y + 8, "[SCROLLBACK] Wheel/PgUp/PgDn | Esc:Live", 0x00FFE066u, 0, true);
    } else {
        vbe_draw_text(168, (int32_t)VBE_TASKBAR_Y + 8, "640x480 | MariFS+B+Tree | F2:Switch", 0x00A8C4F0u, 0, true);
    }
    /* Right live CMOS clock */
    struct CMOSTime now;
    cmos_read_time(&now);
    char clk[16];
    clk[0] = (char)('0' + (now.hour / 10u));
    clk[1] = (char)('0' + (now.hour % 10u));
    clk[2] = ':';
    clk[3] = (char)('0' + (now.minute / 10u));
    clk[4] = (char)('0' + (now.minute % 10u));
    clk[5] = ':';
    clk[6] = (char)('0' + (now.second / 10u));
    clk[7] = (char)('0' + (now.second % 10u));
    clk[8] = '\0';
    vbe_fill_rect(556, (int32_t)VBE_TASKBAR_Y + 5, 78, 22, 0x001E284Au);
    vbe_draw_text(564, (int32_t)VBE_TASKBAR_Y + 8, clk, 0x006EF0FFu, 0, true);
}

void vbe_term_draw_cell(uint8_t row, uint8_t col, char c, uint8_t fg, uint8_t bg) {
    if (!vbe_active || row >= VBE_TERM_ROWS || col >= VBE_TERM_COLS) return;
    term_cells[(uint32_t)row * VBE_TERM_COLS + col] =
        (uint16_t)(uint8_t)c | ((uint16_t)(fg & 0x0Fu) << 8) | ((uint16_t)(bg & 0x0Fu) << 12);
    if (fs_active) return;
    if (scroll_view_offset != 0) {
        scroll_view_offset = 0;
        vbe_term_redraw_all();
        return;
    }
    int32_t px = (int32_t)col * 8;
    int32_t py = (int32_t)row * 16;
    render_cell_to_backbuffer(row, col, row == term_cur_row && col == term_cur_col);
    render_overlay_if_hit(row, col);
    if (compositor_window_count && compositor_window_count() > 0 && compositor_composite_rect)
        compositor_composite_rect(px, py, 8, 16);
    vbe_present_rect(px, py, 8, 16);
}

/*
 * Updates or clears the pinned single-line terminal overlay (used by the live
 * bottom-row `clock` daemon). Clears previous overlay coordinates when moved or
 * blanked, composites any overlapping GUI windows on top, and flushes only the
 * modified pixel strip to the hardware framebuffer.
 */
void vbe_term_draw_span(uint8_t row, uint8_t col, const char *text, uint8_t len, uint8_t fg, uint8_t bg) {
    if (!vbe_active || !text || !len || row >= VBE_TERM_ROWS || col >= VBE_TERM_COLS) return;
    if (len > VBE_TERM_COLS - col) len = (uint8_t)(VBE_TERM_COLS - col);

    bool all_blank = true;
    for (uint8_t i = 0; i < len; ++i) {
        if (text[i] != ' ' && text[i] != '\0') { all_blank = false; break; }
    }

    bool had_old = term_overlay.active;
    uint8_t old_r = term_overlay.row, old_c = term_overlay.col, old_l = term_overlay.len;

    if (all_blank) {
        term_overlay.active = false;
        if (!fs_active && scroll_view_offset == 0) {
            if (had_old)
                vbe_term_redraw_rect((int32_t)old_c * 8, (int32_t)old_r * 16, (int32_t)old_l * 8, 16);
            vbe_term_redraw_rect((int32_t)col * 8, (int32_t)row * 16, (int32_t)len * 8, 16);
        }
        return;
    }

    term_overlay.active = true;
    term_overlay.row = row;
    term_overlay.col = col;
    term_overlay.len = len;
    term_overlay.fg = fg;
    term_overlay.bg = bg;
    memcpy(term_overlay.text, text, len);

    if (fs_active || scroll_view_offset != 0) return;
    if (had_old && (old_r != row || old_c != col || old_l != len))
        vbe_term_redraw_rect((int32_t)old_c * 8, (int32_t)old_r * 16, (int32_t)old_l * 8, 16);

    render_overlay_to_backbuffer();
    int32_t px = (int32_t)col * 8;
    int32_t py = (int32_t)row * 16;
    int32_t pw = (int32_t)len * 8;
    if (compositor_window_count && compositor_window_count() > 0 && compositor_composite_rect)
        compositor_composite_rect(px, py, pw, 16);
    vbe_present_rect(px, py, pw, 16);
}

void vbe_term_set_cursor(uint8_t row, uint8_t col) {
    if (!vbe_active || row >= VBE_TERM_ROWS || col >= VBE_TERM_COLS) return;
    uint8_t old_r = term_cur_row;
    uint8_t old_c = term_cur_col;
    term_cur_row = row;
    term_cur_col = col;
    if (fs_active || scroll_view_offset != 0) return;
    render_cell_to_backbuffer(old_r, old_c, false);
    render_overlay_if_hit(old_r, old_c);
    render_cell_to_backbuffer(row, col, true);
    render_overlay_if_hit(row, col);
    if (compositor_window_count && compositor_window_count() > 0 && compositor_composite_rect) {
        compositor_composite_rect((int32_t)old_c * 8, (int32_t)old_r * 16, 8, 16);
        compositor_composite_rect((int32_t)col * 8, (int32_t)row * 16, 8, 16);
    }
    vbe_present_rect((int32_t)old_c * 8, (int32_t)old_r * 16, 8, 16);
    vbe_present_rect((int32_t)col * 8, (int32_t)row * 16, 8, 16);
}

void vbe_term_redraw_all(void) {
    if (!vbe_active || fs_active) return;
    for (uint8_t r = 0; r < VBE_TERM_ROWS; ++r) {
        for (uint8_t c = 0; c < VBE_TERM_COLS; ++c)
            render_cell_to_backbuffer(r, c, scroll_view_offset == 0 && r == term_cur_row && c == term_cur_col);
    }
    render_overlay_to_backbuffer();
    vbe_draw_taskbar();
    if (compositor_window_count && compositor_window_count() > 0 && compositor_composite_on_vbe)
        compositor_composite_on_vbe();
    vbe_present();
}

/*
 * Redraws only the terminal cells, overlay, taskbar, and GUI windows inside a
 * damaged screen rectangle `(rx, ry, rw, rh)`. Snaps bounds to 8x16 character
 * cells, re-renders wallpaper and text behind moving windows, re-composites
 * windows over that dirty region, and copies only that slice to the LFB.
 */
void vbe_term_redraw_rect(int32_t rx, int32_t ry, int32_t rw, int32_t rh) {
    if (!vbe_active || fs_active || rw <= 0 || rh <= 0) return;
    int32_t x0 = rx < 0 ? 0 : rx;
    int32_t y0 = ry < 0 ? 0 : ry;
    int32_t x1 = (rx + rw > (int32_t)VBE_WIDTH) ? (int32_t)VBE_WIDTH : (rx + rw);
    int32_t y1 = (ry + rh > (int32_t)VBE_HEIGHT) ? (int32_t)VBE_HEIGHT : (ry + rh);
    if (x0 >= x1 || y0 >= y1) return;

    int32_t dx0 = x0, dy0 = y0, dx1 = x1, dy1 = y1;
    if (y0 < (int32_t)VBE_TASKBAR_Y) {
        int32_t term_y1 = y1 > (int32_t)VBE_TASKBAR_Y ? (int32_t)VBE_TASKBAR_Y : y1;
        int32_t cr0 = y0 / 16;
        int32_t cr1 = (term_y1 + 15) / 16;
        int32_t cc0 = x0 / 8;
        int32_t cc1 = (x1 + 7) / 8;
        if (cr1 > (int32_t)VBE_TERM_ROWS) cr1 = (int32_t)VBE_TERM_ROWS;
        if (cc1 > (int32_t)VBE_TERM_COLS) cc1 = (int32_t)VBE_TERM_COLS;
        for (int32_t r = cr0; r < cr1; ++r) {
            for (int32_t c = cc0; c < cc1; ++c)
                render_cell_to_backbuffer((uint8_t)r, (uint8_t)c,
                                          scroll_view_offset == 0 && r == term_cur_row && c == term_cur_col);
        }
        dx0 = cc0 * 8;
        dx1 = cc1 * 8;
        dy0 = cr0 * 16;
        if (y1 <= (int32_t)VBE_TASKBAR_Y) dy1 = cr1 * 16;
        if (term_overlay.active && scroll_view_offset == 0 &&
            (int32_t)term_overlay.row >= cr0 && (int32_t)term_overlay.row < cr1) {
            render_overlay_to_backbuffer();
        }
    }
    if (y1 > (int32_t)VBE_TASKBAR_Y)
        vbe_draw_taskbar();
    if (compositor_window_count && compositor_window_count() > 0 && compositor_composite_rect)
        compositor_composite_rect(dx0, dy0, dx1 - dx0, dy1 - dy0);
    vbe_present_rect(dx0, dy0, dx1 - dx0, dy1 - dy0);
}

void vbe_term_clear(void) {
    if (!vbe_active) return;
    /* Save non-empty lines into color scrollback before clearing! */
    if (scrollback_ring) {
        for (uint32_t r = 0; r < VBE_TERM_ROWS; ++r) {
            bool non_empty = false;
            for (uint32_t c = 0; c < VBE_TERM_COLS; ++c) {
                char ch = (char)(term_cells[r * VBE_TERM_COLS + c] & 0xFFu);
                if (ch != ' ' && ch != '\0') { non_empty = true; break; }
            }
            if (non_empty) {
                memcpy(&scrollback_ring[scrollback_head * VBE_TERM_COLS],
                       &term_cells[r * VBE_TERM_COLS],
                       VBE_TERM_COLS * sizeof(uint16_t));
                scrollback_head = (scrollback_head + 1u) % VBE_SCROLLBACK_MAX;
                if (scrollback_count < VBE_SCROLLBACK_MAX) scrollback_count++;
            }
        }
    }
    for (uint32_t i = 0; i < VBE_TERM_ROWS * VBE_TERM_COLS; ++i)
        term_cells[i] = 0x0F20u;
    term_cur_row = 0;
    term_cur_col = 0;
    scroll_view_offset = 0;
    vbe_term_redraw_all();
}

/*
 * Scrolls the VBE terminal up by one line when output passes the bottom row.
 * Archives the departing top row with full EGA colors into the 512-line circular
 * scrollback buffer, shifts remaining rows upward, clears the bottom row, and
 * redraws the screen if the user is viewing the live terminal.
 */
void vbe_term_scroll_up(void) {
    if (!vbe_active) return;
    /* Save top row with EXACT colors into full-color scrollback ring buffer! */
    if (scrollback_ring) {
        memcpy(&scrollback_ring[scrollback_head * VBE_TERM_COLS],
               &term_cells[0],
               VBE_TERM_COLS * sizeof(uint16_t));
        scrollback_head = (scrollback_head + 1u) % VBE_SCROLLBACK_MAX;
        if (scrollback_count < VBE_SCROLLBACK_MAX) scrollback_count++;
    }
    memmove(term_cells, term_cells + VBE_TERM_COLS,
            (VBE_TERM_ROWS - 1u) * VBE_TERM_COLS * sizeof(uint16_t));
    for (uint32_t c = 0; c < VBE_TERM_COLS; ++c)
        term_cells[(VBE_TERM_ROWS - 1u) * VBE_TERM_COLS + c] = 0x0F20u;
    if (!fs_active && scroll_view_offset == 0)
        vbe_term_redraw_all();
}

int32_t vbe_term_scroll_view(int32_t delta_lines) {
    if (!vbe_active || fs_active) return 0;
    int32_t next = (delta_lines == -999999) ? 0 : (scroll_view_offset + delta_lines);
    if (next < 0) next = 0;
    if (next > (int32_t)scrollback_count) next = (int32_t)scrollback_count;
    if (next != scroll_view_offset) {
        scroll_view_offset = next;
        vbe_term_redraw_all();
    }
    return scroll_view_offset;
}

int32_t vbe_term_get_scroll_offset(void) {
    return scroll_view_offset;
}

/* ============================================================================
 *  Anime Waifu / Marisa Kirisame Boot Opening Animation
 * ============================================================================ */
static void boot_delay_ticks(uint32_t ticks) {
    /* Before PIT IRQ0 is started, use calibrated I/O port wait (~10ms per tick) */
    for (uint32_t t = 0; t < ticks; ++t) {
        for (uint32_t i = 0; i < 650u; ++i)
            io_wait();
    }
}

static bool boot_key_pressed(void) {
    struct KeyboardEvent ev;
    while (keyboard_read_event(&ev)) {
        if (ev.pressed) return true;
    }
    return false;
}

/*
 * Plays the graphical MariOS boot splash animation before launching the shell.
 * Expands a radial starburst shockwave to reveal the loaded wallpaper, draws a
 * frosted progress card with animated stars, and lets any keypress skip straight
 * to the interactive terminal.
 */
void vbe_play_boot_animation(void) {
    if (!vbe_active || !vbe_back || !vbe_wall) return;

    /* Phase 1: Radial Master-Spark / Starburst reveal of the anime waifu wallpaper */
    const int32_t cx = (int32_t)VBE_WIDTH / 2;
    const int32_t cy = (int32_t)VBE_HEIGHT / 2;
    const int32_t total_steps = 22;
    for (int32_t step = 1; step <= total_steps; ++step) {
        if (boot_key_pressed()) break;
        int32_t r = (step * 420) / total_steps;
        int32_t r2 = r * r;
        int32_t ring_in2 = (r > 18) ? (r - 18) * (r - 18) : 0;

        for (int32_t y = 0; y < (int32_t)VBE_HEIGHT; ++y) {
            int32_t dy = y - cy;
            int32_t dy2 = dy * dy;
            uint32_t *dst = vbe_back + (uint32_t)y * VBE_WIDTH;
            const uint32_t *wsrc = vbe_wall + (uint32_t)y * VBE_WIDTH;
            for (int32_t x = 0; x < (int32_t)VBE_WIDTH; ++x) {
                int32_t dx = x - cx;
                int32_t d2 = dx * dx + dy2;
                if (d2 <= ring_in2) {
                    dst[x] = wsrc[x];
                } else if (d2 <= r2) {
                    /* Golden Master Spark shockwave ring! */
                    uint32_t spark = ((x + y + step * 7) & 8) ? 0x00FFE470u : 0x0080D8FFu;
                    dst[x] = alpha_blend(wsrc[x], spark, 195u);
                } else {
                    dst[x] = 0x00070A16u;
                }
            }
        }

        /* Animated glowing stars & MariOS Kirisame banner */
        for (int32_t s = 0; s < 14; ++s) {
            int32_t sx = (s * 47 + step * 19) % (int32_t)VBE_WIDTH;
            int32_t sy = (s * 31 + step * 11) % (int32_t)(VBE_HEIGHT - 80);
            uint32_t sc = (s & 1) ? 0x00FFE66Du : 0x0090E8FFu;
            vbe_fill_rect(sx - 3, sy, 7, 1, sc);
            vbe_fill_rect(sx, sy - 3, 1, 7, sc);
        }

        /* Sleek translucent glass splash card */
        vbe_blend_rect(120, 172, 400, 132, 0x000D142Cu, 200u);
        vbe_fill_rect(120, 172, 400, 3, 0x00FFE066u);
        vbe_fill_rect(120, 301, 400, 3, 0x006EF0FFu);

        vbe_draw_text(176, 192, "*   M a r i O S _ k i r i s a m e   *", 0x00FFE066u, 0, true);
        vbe_draw_text(176, 218, "IF2130 Operating System - x86 32-bit", 0x00F0F6FFu, 0, true);
        vbe_draw_text(162, 240, "MariFS+B+Tree | MXEF | Compositor | UDP", 0x0088D8FFu, 0, true);

        /* Progress bar */
        vbe_fill_rect(152, 268, 336, 14, 0x001A2444u);
        int32_t fill_w = (step * 332) / total_steps;
        vbe_fill_rect(154, 270, fill_w, 10, 0x00FFE066u);
        vbe_present();
        boot_delay_ticks(2);
    }

    /* Brief hold so user admires the reveal */
    for (int32_t h = 0; h < 8; ++h) {
        if (boot_key_pressed()) break;
        boot_delay_ticks(2);
    }
    vbe_term_redraw_all();
}

/* ============================================================================
 *  Exclusive Fullscreen Mode (DOOM 320x200x8, Pac-Man, Graphical Bad Apple)
 * ============================================================================ */
bool vbe_is_fullscreen(void) { return fs_active; }
uint32_t vbe_fullscreen_owner(void) { return fs_owner_pid; }

bool vbe_enter_fullscreen(uint32_t owner_pid, const uint8_t *palette_rgb768) {
    if (!vbe_active || owner_pid == 0) return false;
    if (fs_active && fs_owner_pid != owner_pid) return false;
    fs_active = true;
    fs_owner_pid = owner_pid;
    fs_cinema_chrome_drawn = false;
    if (palette_rgb768) {
        for (uint32_t i = 0; i < 256u; ++i) {
            uint32_t r = ((uint32_t)(palette_rgb768[i * 3u + 0u] & 0x3Fu) * 255u) / 63u;
            uint32_t g = ((uint32_t)(palette_rgb768[i * 3u + 1u] & 0x3Fu) * 255u) / 63u;
            uint32_t b = ((uint32_t)(palette_rgb768[i * 3u + 2u] & 0x3Fu) * 255u) / 63u;
            fs_palette32[i] = (r << 16) | (g << 8) | b;
        }
    } else {
        for (uint32_t i = 0; i < 256u; ++i)
            fs_palette32[i] = (i << 16) | (i << 8) | i;
    }
    memset(vbe_back, 0, VBE_FRAME_BYTES);
    vbe_present();
    return true;
}

void vbe_exit_fullscreen(void) {
    if (!fs_active) return;
    fs_active = false;
    fs_owner_pid = 0;
    vbe_term_redraw_all();
}

bool vbe_set_palette(uint32_t caller_pid, const uint8_t *palette_rgb768) {
    if (!vbe_active || !fs_active || fs_owner_pid != caller_pid || !palette_rgb768)
        return false;
    for (uint32_t i = 0; i < 256u; ++i) {
        uint32_t r = ((uint32_t)(palette_rgb768[i * 3u + 0u] & 0x3Fu) * 255u) / 63u;
        uint32_t g = ((uint32_t)(palette_rgb768[i * 3u + 1u] & 0x3Fu) * 255u) / 63u;
        uint32_t b = ((uint32_t)(palette_rgb768[i * 3u + 2u] & 0x3Fu) * 255u) / 63u;
        fs_palette32[i] = (r << 16) | (g << 8) | b;
    }
    return true;
}

/*
 * Presents a 320x200 8-bit paletted frame (from DOOM or Pac-Man) onto the
 * 640x480x32bpp VBE screen. Expands each indexed pixel through `fs_palette32`
 * at 2x horizontal and vertical scale (640x400 centered at y=40), writing each
 * doubled scanline directly to the LFB with `rep movsl`.
 */
bool vbe_blit_mode13h(uint32_t caller_pid, const uint8_t *pixels320x200) {
    if (!vbe_active || !fs_active || fs_owner_pid != caller_pid || !pixels320x200 || !vbe_lfb)
        return false;
    /* Blit 320x200 scaled 2x -> 640x400 centered vertically (y=40..439) via burst rep movsl */
    static uint32_t line_buf[VBE_WIDTH];
    const uint32_t y_offset = 40u;
    for (uint32_t y = 0; y < 200u; ++y) {
        const uint8_t *src = pixels320x200 + y * 320u;
        uint32_t *out = line_buf;
        for (uint32_t x = 0; x < 320u; ++x) {
            uint32_t c = fs_palette32[src[x]];
            out[0] = c;
            out[1] = c;
            out += 2;
        }
        volatile uint32_t *dst0 = vbe_lfb + (y_offset + y * 2u) * VBE_WIDTH;
        volatile uint32_t *dst1 = dst0 + VBE_WIDTH;
        void *d0 = (void *)dst0;
        const void *s0 = line_buf;
        uint32_t n0 = VBE_WIDTH;
        __asm__ volatile("cld; rep movsl" : "+D"(d0), "+S"(s0), "+c"(n0) : : "memory");
        void *d1 = (void *)dst1;
        const void *s1 = line_buf;
        uint32_t n1 = VBE_WIDTH;
        __asm__ volatile("cld; rep movsl" : "+D"(d1), "+S"(s1), "+c"(n1) : : "memory");
    }
    return true;
}

/*
 * Presents an 8-bit grayscale video frame (such as 480x360 Bad Apple) centered
 * on the VBE screen with a one-time cinema border and title. Diffs every row
 * against `vbe_back` and transfers only the changed horizontal span per scanline
 * to the LFB via `rep movsl` to maximize playback framerate.
 */
bool vbe_blit_gray_rect(uint32_t caller_pid, const uint8_t *gray, uint32_t w, uint32_t h) {
    if (!vbe_active || !fs_active || fs_owner_pid != caller_pid || !gray || !vbe_lfb || !vbe_back)
        return false;
    if (w == 0 || h == 0 || w > VBE_WIDTH || h > VBE_HEIGHT) return false;

    uint32_t ox = (VBE_WIDTH - w) / 2u;
    uint32_t oy = (VBE_HEIGHT - h) / 2u;

    /* Draw subtle cinema border + title once when video is centered (e.g. native 480x360) */
    if (!fs_cinema_chrome_drawn && (w < VBE_WIDTH || h < VBE_HEIGHT)) {
        fs_cinema_chrome_drawn = true;
        vbe_fill_rect(0, 0, (int32_t)VBE_WIDTH, (int32_t)VBE_HEIGHT, 0x00070912u);
        if (ox >= 2u && oy >= 2u) {
            vbe_fill_rect((int32_t)ox - 2, (int32_t)oy - 2, (int32_t)w + 4, 2, 0x002B3654u);
            vbe_fill_rect((int32_t)ox - 2, (int32_t)(oy + h), (int32_t)w + 4, 2, 0x002B3654u);
            vbe_fill_rect((int32_t)ox - 2, (int32_t)oy, 2, (int32_t)h, 0x002B3654u);
            vbe_fill_rect((int32_t)(ox + w), (int32_t)oy, 2, (int32_t)h, 0x002B3654u);
        }
        if (oy >= 32u) {
            vbe_draw_text(132, (int32_t)oy - 32, "Touhou - Bad Apple!!  |  MariOS_kirisame", 0x00FFE066u, 0, true);
        }
        if (oy + h + 28u <= VBE_HEIGHT) {
            vbe_draw_text(164, (int32_t)(oy + h + 14u), "Native 480x360 + SB16 Audio  |  Q / Esc: Exit", 0x0090A8C8u, 0, true);
        }
        /* Zero the video viewport inside vbe_back so initial dirty-span compares cleanly */
        for (uint32_t y = 0; y < h; ++y)
            memset(vbe_back + (oy + y) * VBE_WIDTH + ox, 0, w * 4u);
        vbe_present();
    }

    /* Fast dirty-span update: compare against RAM backbuffer and copy ONLY changed pixel spans to LFB */
    for (uint32_t y = 0; y < h; ++y) {
        const uint8_t *src = gray + y * w;
        uint32_t *bdst = vbe_back + (oy + y) * VBE_WIDTH + ox;
        uint32_t first_x = w;
        uint32_t last_x = 0;
        for (uint32_t x = 0; x < w; ++x) {
            uint8_t g = src[x];
            if ((uint8_t)bdst[x] != g) {
                bdst[x] = (uint32_t)g * 0x00010101u;
                if (first_x == w) first_x = x;
                last_x = x;
            }
        }
        if (first_x < w) {
            uint32_t cnt = last_x - first_x + 1u;
            void *ldst = (void *)(vbe_lfb + (oy + y) * VBE_WIDTH + ox + first_x);
            const void *lsrc = bdst + first_x;
            __asm__ volatile("cld; rep movsl" : "+D"(ldst), "+S"(lsrc), "+c"(cnt) : : "memory");
        }
    }
    return true;
}

bool vbe_blit_rgb32(uint32_t caller_pid, const uint32_t *pixels, uint32_t w, uint32_t h) {
    if (!vbe_active || !fs_active || fs_owner_pid != caller_pid || !pixels || !vbe_lfb)
        return false;
    if (w == VBE_WIDTH && h == VBE_HEIGHT) {
        void *dst = (void *)vbe_lfb;
        const void *src = pixels;
        uint32_t dwords = VBE_FRAME_PIXELS;
        __asm__ volatile("cld; rep movsl" : "+D"(dst), "+S"(src), "+c"(dwords) : : "memory");
        return true;
    }
    uint32_t ox = (w < VBE_WIDTH) ? (VBE_WIDTH - w) / 2u : 0u;
    uint32_t oy = (h < VBE_HEIGHT) ? (VBE_HEIGHT - h) / 2u : 0u;
    uint32_t cw = (w < VBE_WIDTH) ? w : VBE_WIDTH;
    uint32_t ch = (h < VBE_HEIGHT) ? h : VBE_HEIGHT;
    for (uint32_t y = 0; y < ch; ++y) {
        void *dst = (void *)(vbe_lfb + (oy + y) * VBE_WIDTH + ox);
        const void *src = pixels + y * w;
        uint32_t cnt = cw;
        __asm__ volatile("cld; rep movsl" : "+D"(dst), "+S"(src), "+c"(cnt) : : "memory");
    }
    return true;
}
