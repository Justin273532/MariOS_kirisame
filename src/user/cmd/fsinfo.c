#include "user/lib/userlib.h"

/*
 * Queries `SYS_FS_INFO` and prints live MariFS diagnostics: used/total disk
 * capacity in KiB, free block count, entry table occupancy, and B+ Tree index
 * metrics (height, node count, indexed keys, and last lookup hop count).
 */
int main(int argc, char **argv) {
    (void)argc; (void)argv;
    struct MariFSInfo info;
    if (user_syscall(SYS_FS_INFO, (uintptr_t)&info, 0, 0) != 0) return 1;
    uint32_t used_kb = ((info.total_blocks - info.free_blocks) * 512u) / 1024u;
    uint32_t total_kb = (info.total_blocks * 512u) / 1024u;
    u_puts_color("=== MariFS v1 (Custom Extent FS + B+ Tree Index) ===\n", U_COLOR_YELLOW);
    u_puts("  Disk usage    : "); u_put_u32(used_kb, U_COLOR_CYAN); u_puts(" KiB / ");
    u_put_u32(total_kb, U_COLOR_CYAN); u_puts(" KiB\n");
    u_puts("  Free blocks   : "); u_put_u32(info.free_blocks, U_COLOR_GREEN); u_putc('\n');
    u_puts("  Entries used  : "); u_put_u32(info.used_entries, U_COLOR_GREEN);
    u_puts(" / "); u_put_u32(info.total_entries, U_COLOR_WHITE); u_putc('\n');
    u_puts("  B+ Tree Index : height="); u_put_u32(info.btree_height, U_COLOR_YELLOW);
    u_puts(" nodes="); u_put_u32(info.btree_nodes, U_COLOR_YELLOW);
    u_puts(" keys="); u_put_u32(info.btree_keys, U_COLOR_YELLOW);
    u_puts(" last_hops="); u_put_u32(info.btree_last_hops, U_COLOR_CYAN); u_putc('\n');
    return 0;
}
