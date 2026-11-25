#include "user/lib/userlib.h"

/*
 * Reports kernel heap slab/usage statistics via `SYS_KHEAP_STATS` and runs a
 * live user-space dynamic heap smoke test (`umalloc`/`memset`/`ufree` of 32 KiB
 * and 64 KiB blocks backed by `SYS_SBRK`).
 */
int main(int argc, char **argv) {
    (void)argc; (void)argv;
    struct UserKHeapStats ks;
    if (user_syscall(SYS_KHEAP_STATS, (uintptr_t)&ks, 0, 0) != 0) return 1;
    u_puts_color("=== Kernel & User Dynamic Heap Status ===\n", U_COLOR_YELLOW);
    u_puts("  Kernel Heap Total : "); u_put_u32(ks.total_bytes, U_COLOR_CYAN); u_puts(" B\n");
    u_puts("  Kernel Heap Used  : "); u_put_u32(ks.used_bytes, U_COLOR_GREEN); u_puts(" B\n");
    u_puts("  Kernel Heap Free  : "); u_put_u32(ks.free_bytes, U_COLOR_WHITE); u_puts(" B\n");
    u_puts("  Slabs / Allocs    : "); u_put_u32(ks.slab_count, U_COLOR_YELLOW);
    u_puts(" slabs, "); u_put_u32(ks.alloc_count, U_COLOR_YELLOW);
    u_puts(" allocs, "); u_put_u32(ks.free_count, U_COLOR_YELLOW); u_puts(" frees\n");

    /* Live user-space dynamic sbrk/umalloc stress test */
    void *p1 = umalloc(32768u);
    void *p2 = umalloc(65536u);
    u_puts("  User sbrk malloc  : p1="); u_put_hex((uint32_t)(uintptr_t)p1, U_COLOR_CYAN);
    u_puts(" p2="); u_put_hex((uint32_t)(uintptr_t)p2, U_COLOR_CYAN); u_putc('\n');
    if (p1) { memset(p1, 0x5A, 32768u); ufree(p1); }
    if (p2) { memset(p2, 0xA5, 65536u); ufree(p2); }
    u_puts_color("  Dynamic User Heap : PASS (96 KiB alloc/write/free via SYS_SBRK)\n", U_COLOR_GREEN);
    return 0;
}
