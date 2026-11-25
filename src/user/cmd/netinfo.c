#include "user/lib/userlib.h"

static void put_hex2(uint8_t v, uint8_t color) {
    static const char hx[] = "0123456789ABCDEF";
    char s[2] = { hx[(v >> 4) & 0xFu], hx[v & 0xFu] };
    u_puts_len(s, 2u, color);
}

/*
 * Queries `SYS_NET_INFO` (polling the RTL8139 RX ring first) and prints NIC
 * presence, 6-byte hardware MAC address, static IPv4/netmask/gateway settings,
 * and cumulative Ethernet frame and UDP packet TX/RX counters.
 */
int main(int argc, char **argv) {
    (void)argc; (void)argv;
    struct UserNetInfo ni;
    if (user_syscall(SYS_NET_INFO, (uintptr_t)&ni, 0, 0) != 0) return 1;
    u_puts_color("=== MariOS Network Card (RTL8139 + UDP/IPv4/ARP) ===\n", U_COLOR_YELLOW);
    u_puts("  NIC Status : ");
    u_puts_color(ni.present ? "ONLINE (Realtek RTL8139 PCI)\n" : "NOT DETECTED\n",
                 ni.present ? U_COLOR_GREEN : U_COLOR_RED);
    u_puts("  MAC Addr   : ");
    for (int i = 0; i < 6; ++i) {
        if (i) u_putc(':');
        put_hex2(ni.mac[i], U_COLOR_CYAN);
    }
    u_putc('\n');
    u_puts("  IPv4 Addr  : "); u_put_ipv4(ni.ip, U_COLOR_GREEN); u_putc('\n');
    u_puts("  Netmask    : "); u_put_ipv4(ni.netmask, U_COLOR_WHITE); u_putc('\n');
    u_puts("  Gateway    : "); u_put_ipv4(ni.gateway, U_COLOR_WHITE); u_putc('\n');
    u_puts("  Frames     : TX="); u_put_u32(ni.tx_packets, U_COLOR_YELLOW);
    u_puts(" RX="); u_put_u32(ni.rx_packets, U_COLOR_YELLOW); u_putc('\n');
    u_puts("  UDP Pkts   : TX="); u_put_u32(ni.udp_tx, U_COLOR_CYAN);
    u_puts(" RX="); u_put_u32(ni.udp_rx, U_COLOR_CYAN); u_putc('\n');
    return 0;
}
