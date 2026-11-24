#include "user/lib/userlib.h"

#define W 200u
#define H 140u

static uint32_t fb[W * H];

static void fill_r(uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t col) {
    for (uint32_t r = y; r < y + h && r < H; ++r)
        for (uint32_t c = x; c < x + w && c < W; ++c)
            fb[r * W + c] = col;
}

int main(int argc, char **argv) {
    (void)argc; (void)argv;
    struct UserWinCreateReq req = { .x = 426, .y = 204, .width = W, .height = H, .title = "SysMon + Mouse" };
    int32_t win = user_syscall(SYS_WIN_CREATE, (uintptr_t)&req, 0, 0);
    if (win < 0) return 1;

    uint32_t last_tick = 0;
    for (;;) {
        struct UserWinEvent ev;
        while (user_syscall(SYS_WIN_POLL_EVENT, (uint32_t)win, (uintptr_t)&ev, 0) == 1) {
            if (ev.type == WIN_EVENT_CLOSE ||
                (ev.type == WIN_EVENT_KEY && ev.pressed && (ev.key == USER_KEY_ESCAPE || ev.character == 'q'))) {
                (void)user_syscall(SYS_WIN_DESTROY, (uint32_t)win, 0, 0);
                return 0;
            }
        }
        uint32_t now = (uint32_t)user_syscall(SYS_GET_TICKS, 0, 0, 0);
        if (now - last_tick >= 10u) {
            last_tick = now;
            struct UserKHeapStats ks;
            struct MariFSInfo fi;
            struct UserMouseState ms;
            struct UserNetInfo ni;
            (void)user_syscall(SYS_KHEAP_STATS, (uintptr_t)&ks, 0, 0);
            (void)user_syscall(SYS_FS_INFO, (uintptr_t)&fi, 0, 0);
            (void)user_syscall(SYS_MOUSE_STATE, (uintptr_t)&ms, 0, 0);
            (void)user_syscall(SYS_NET_INFO, (uintptr_t)&ni, 0, 0);

            fill_r(0, 0, W, H, 0x0012182Au);
            /* Bar 1: Kernel Heap usage */
            uint32_t heap_pct = ks.total_bytes ? (ks.used_bytes * 176u) / ks.total_bytes : 0;
            fill_r(12, 16, 176, 14, 0x0024304Cu);
            fill_r(12, 16, heap_pct > 176u ? 176u : heap_pct, 14, 0x005CF29Du);

            /* Bar 2: MariFS Disk usage */
            uint32_t fs_used = fi.total_blocks ? ((fi.total_blocks - fi.free_blocks) * 176u) / fi.total_blocks : 0;
            fill_r(12, 44, 176, 14, 0x0024304Cu);
            fill_r(12, 44, fs_used > 176u ? 176u : fs_used, 14, 0x00FFE066u);

            /* Bar 3: Live Mouse Radar box */
            fill_r(12, 72, 176, 56, 0x001B233Au);
            uint32_t mx = 14u + ((uint32_t)ms.x * 168u) / 640u;
            uint32_t my = 74u + ((uint32_t)ms.y * 48u) / 480u;
            fill_r(mx, my, 6, 6, ms.buttons ? 0x00FF6B7Bu : 0x006EF0FFu);

            /* NIC heartbeat LED */
            fill_r(176, 4, 12, 8, ni.present ? 0x005CF29Du : 0x00FF6B7Bu);
            (void)user_syscall(SYS_WIN_PRESENT, (uint32_t)win, (uintptr_t)fb, 0);
        }
        (void)user_syscall(SYS_YIELD, 0, 0, 0);
    }
}
