#include "user/lib/userlib.h"

#define W 200u
#define H 152u

static uint32_t fb[W * H];

static void fill_r(uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t col) {
    for (uint32_t r = y; r < y + h && r < H; ++r)
        for (uint32_t c = x; c < x + w && c < W; ++c)
            fb[r * W + c] = col;
}

/* Crisp 3x5 bitmap font (5 rows x 3 cols, bit 2..0 per row) for readable live labels */
#define G35(r0,r1,r2,r3,r4) (((uint16_t)(r0)<<12)|((uint16_t)(r1)<<9)|((uint16_t)(r2)<<6)|((uint16_t)(r3)<<3)|(uint16_t)(r4))
static uint16_t glyph3x5(char ch) {
    if (ch >= 'a' && ch <= 'z') ch = (char)(ch - ('a' - 'A'));
    switch (ch) {
        case '0': return G35(7,5,5,5,7); case '1': return G35(2,6,2,2,7);
        case '2': return G35(7,1,7,4,7); case '3': return G35(7,1,7,1,7);
        case '4': return G35(5,5,7,1,1); case '5': return G35(7,4,7,1,7);
        case '6': return G35(7,4,7,5,7); case '7': return G35(7,1,1,2,2);
        case '8': return G35(7,5,7,5,7); case '9': return G35(7,5,7,1,7);
        case '%': return G35(5,1,2,4,5); case ':': return G35(0,2,0,2,0);
        case ',': return G35(0,0,0,2,4); case '.': return G35(0,0,0,0,2);
        case '/': return G35(1,1,2,4,4); case '-': return G35(0,0,7,0,0);
        case 'A': return G35(2,5,7,5,5); case 'B': return G35(6,5,6,5,6);
        case 'C': return G35(3,4,4,4,3); case 'D': return G35(6,5,5,5,6);
        case 'E': return G35(7,4,6,4,7); case 'F': return G35(7,4,6,4,4);
        case 'G': return G35(3,4,5,5,3); case 'H': return G35(5,5,7,5,5);
        case 'I': return G35(7,2,2,2,7); case 'K': return G35(5,5,6,5,5);
        case 'L': return G35(4,4,4,4,7); case 'M': return G35(5,7,7,5,5);
        case 'N': return G35(5,7,7,7,5); case 'O': return G35(2,5,5,5,2);
        case 'P': return G35(6,5,6,4,4); case 'R': return G35(6,5,6,5,5);
        case 'S': return G35(3,4,2,1,6); case 'T': return G35(7,2,2,2,2);
        case 'U': return G35(5,5,5,5,7); case 'V': return G35(5,5,5,5,2);
        case 'X': return G35(5,5,2,5,5); case 'Y': return G35(5,5,2,2,2);
        default:  return 0u;
    }
}

static void draw_str(uint32_t x, uint32_t y, const char *s, uint32_t col) {
    while (*s) {
        uint16_t m = glyph3x5(*s++);
        for (uint32_t r = 0; r < 5u; ++r) {
            for (uint32_t c = 0; c < 3u; ++c) {
                if (m & (1u << (14u - (r * 3u + c)))) {
                    if (x + c < W && y + r < H)
                        fb[(y + r) * W + (x + c)] = col;
                }
            }
        }
        x += 4u;
    }
}

static char *append_u32(char *p, uint32_t v) {
    char tmp[12];
    int n = 0;
    do { tmp[n++] = (char)('0' + (v % 10u)); v /= 10u; } while (v);
    while (n--) *p++ = tmp[n];
    *p = '\0';
    return p;
}

static char *append_str(char *p, const char *s) {
    while (*s) *p++ = *s++;
    *p = '\0';
    return p;
}

/*
 * GUI System Monitor (`sysmon`) running inside a compositor window. Polls kernel
 * heap, MariFS disk usage, process list, RTL8139 network status, and live mouse
 * coordinates every 100 ms (10 PIT ticks), renders usage bars and a mouse radar
 * box into an RGB32 buffer, and presents updates via `SYS_WIN_PRESENT`.
 */
int main(int argc, char **argv) {
    (void)argc; (void)argv;
    struct UserWinCreateReq req = { .x = 426, .y = 200, .width = W, .height = H, .title = "SysMon + Mouse" };
    int32_t win = user_syscall(SYS_WIN_CREATE, (uintptr_t)&req, 0, 0);
    if (win < 0) return 1;

    uint32_t last_tick = 0;
    bool first = true;
    for (;;) {
        struct UserWinEvent ev;
        while (user_syscall(SYS_WIN_POLL_EVENT, (uint32_t)win, (uintptr_t)&ev, 0) == 1) {
            if (ev.type == WIN_EVENT_CLOSE ||
                (ev.type == WIN_EVENT_KEY && ev.pressed && (ev.key == USER_KEY_ESCAPE || ev.character == 'q' || ev.character == 'Q'))) {
                (void)user_syscall(SYS_WIN_DESTROY, (uint32_t)win, 0, 0);
                return 0;
            }
        }
        uint32_t now = (uint32_t)user_syscall(SYS_GET_TICKS, 0, 0, 0);
        if (first || (now - last_tick >= 10u)) {
            first = false;
            last_tick = now;
            struct UserKHeapStats ks;
            struct MariFSInfo fi;
            struct UserMouseState ms;
            struct UserNetInfo ni;
            struct UserProcessInfo procs[16];
            (void)user_syscall(SYS_KHEAP_STATS, (uintptr_t)&ks, 0, 0);
            (void)user_syscall(SYS_FS_INFO, (uintptr_t)&fi, 0, 0);
            (void)user_syscall(SYS_MOUSE_STATE, (uintptr_t)&ms, 0, 0);
            (void)user_syscall(SYS_NET_INFO, (uintptr_t)&ni, 0, 0);
            int32_t nproc = user_syscall(SYS_PS, (uintptr_t)procs, 16u, 0);
            if (nproc < 0) nproc = 0;

            fill_r(0, 0, W, H, 0x0012182Au);

            /* Section 1: Kernel Heap Usage Bar + Live Label */
            uint32_t heap_pct = ks.total_bytes ? (ks.used_bytes * 100u) / ks.total_bytes : 0;
            uint32_t heap_w   = ks.total_bytes ? (ks.used_bytes * 176u) / ks.total_bytes : 0;
            char lbl[48];
            char *p = append_str(lbl, "HEAP ");
            p = append_u32(p, heap_pct);
            p = append_str(p, "% ");
            p = append_u32(p, ks.used_bytes / 1024u);
            p = append_str(p, "/");
            p = append_u32(p, ks.total_bytes / 1024u);
            append_str(p, "K");
            draw_str(12, 6, lbl, 0x005CF29Du);
            fill_r(12, 14, 176, 12, 0x0024304Cu);
            fill_r(12, 14, heap_w > 176u ? 176u : (heap_w ? heap_w : 2u), 12, 0x005CF29Du);

            /* Section 2: MariFS 64 MiB Disk Usage Bar + Live Label */
            uint32_t used_blk = fi.total_blocks >= fi.free_blocks ? (fi.total_blocks - fi.free_blocks) : 0;
            uint32_t disk_pct = fi.total_blocks ? (used_blk * 100u) / fi.total_blocks : 0;
            uint32_t disk_w   = fi.total_blocks ? (used_blk * 176u) / fi.total_blocks : 0;
            p = append_str(lbl, "DISK ");
            p = append_u32(p, disk_pct);
            p = append_str(p, "% ");
            p = append_u32(p, used_blk / 2048u);
            p = append_str(p, "/");
            p = append_u32(p, fi.total_blocks / 2048u);
            append_str(p, "M");
            draw_str(12, 32, lbl, 0x00FFE066u);
            fill_r(12, 40, 176, 12, 0x0024304Cu);
            fill_r(12, 40, disk_w > 176u ? 176u : (disk_w ? disk_w : 2u), 12, 0x00FFE066u);

            /* Section 3: Process Count & Network Status */
            p = append_str(lbl, "PROC:");
            p = append_u32(p, (uint32_t)nproc);
            p = append_str(p, "  NET:");
            append_str(p, ni.present ? "OK" : "NO");
            draw_str(12, 58, lbl, 0x00B8DCFFu);
            fill_r(176, 57, 12, 7, ni.present ? 0x005CF29Du : 0x00FF6B7Bu);

            /* Section 4: Live Mouse Coordinates & Radar Box */
            p = append_str(lbl, "MOUSE ");
            p = append_u32(p, (uint32_t)(ms.x >= 0 ? ms.x : 0));
            p = append_str(p, ",");
            p = append_u32(p, (uint32_t)(ms.y >= 0 ? ms.y : 0));
            if (ms.buttons & 1u) append_str(p, " L");
            else if (ms.buttons & 2u) append_str(p, " R");
            draw_str(12, 72, lbl, 0x006EF0FFu);

            fill_r(12, 82, 176, 60, 0x001B233Au);
            uint32_t mx = 14u + ((uint32_t)(ms.x >= 0 ? ms.x : 0) * 166u) / 640u;
            uint32_t my = 84u + ((uint32_t)(ms.y >= 0 ? ms.y : 0) * 50u) / 480u;
            fill_r(mx, my, 6, 6, ms.buttons ? 0x00FF6B7Bu : 0x006EF0FFu);

            (void)user_syscall(SYS_WIN_PRESENT, (uint32_t)win, (uintptr_t)fb, 0);
        }
        (void)user_syscall(SYS_YIELD, 0, 0, 0);
    }
}
