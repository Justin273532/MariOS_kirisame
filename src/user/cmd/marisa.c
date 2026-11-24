#include "user/lib/userlib.h"

int main(int argc, char **argv) {
    (void)argc; (void)argv;
    struct MariFSInfo fi;
    struct UserKHeapStats ks;
    struct UserNetInfo ni;
    (void)user_syscall(SYS_FS_INFO, (uintptr_t)&fi, 0, 0);
    (void)user_syscall(SYS_KHEAP_STATS, (uintptr_t)&ks, 0, 0);
    (void)user_syscall(SYS_NET_INFO, (uintptr_t)&ni, 0, 0);

    u_puts_color("          /\\          ", U_COLOR_YELLOW); u_puts_color("DaffaMT@MariOS_kirisame\n", U_COLOR_GREEN);
    u_puts_color("         /  \\         ", U_COLOR_YELLOW); u_puts("-----------------------\n");
    u_puts_color("     ___/____\\___     ", U_COLOR_YELLOW); u_puts("OS      : MariOS_kirisame (x86 32-bit)\n");
    u_puts_color("    /   (o  o)   \\    ", U_COLOR_WHITE);  u_puts("Display : Bochs VBE 640x480x32bpp + Waifu BG\n");
    u_puts_color("   (  ~  \\__/  ~  )   ", U_COLOR_WHITE);  u_puts("FS      : MariFS 64 MiB + B+ Tree (h=");
    u_put_u32(fi.btree_height, U_COLOR_CYAN); u_puts(")\n");
    u_puts_color("    \\  /\\____/\\  /    ", U_COLOR_CYAN);   u_puts("Exec    : MXEF Section-Protected + crt0.o\n");
    u_puts_color("     \\/  *  *  \\/     ", U_COLOR_CYAN);   u_puts("Heap    : Kernel ");
    u_put_u32(ks.used_bytes / 1024u, U_COLOR_YELLOW); u_puts(" KiB / User SYS_SBRK\n");
    u_puts_color("    * MASTER SPARK *  ", U_COLOR_MAGENTA);u_puts("Network : RTL8139 ");
    u_put_ipv4(ni.ip, U_COLOR_GREEN); u_puts(" (UDP/ARP)\n");
    u_puts_color("   \"Ze~! It's not stealing, I'm just borrowing it!\"\n", U_COLOR_YELLOW);
    return 0;
}
