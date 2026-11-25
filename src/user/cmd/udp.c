#include "user/lib/userlib.h"

/*
 * User-space UDP networking utility supporting three subcommands: `selftest`
 * (binds port 9001 and verifies loopback TX/RX), `send <ip> <port> <msg>`
 * (builds and transmits a UDP datagram via RTL8139), and `listen <port>` (binds
 * a port and prints arriving packets until Q/Esc is pressed).
 */
int main(int argc, char **argv) {
    if (argc < 2) {
        u_puts_color("usage:\n", U_COLOR_YELLOW);
        u_puts("  udp selftest\n");
        u_puts("  udp send <ipv4> <port> <message>\n");
        u_puts("  udp listen <port>\n");
        return 1;
    }

    if (u_streq(argv[1], "selftest")) {
        uint16_t port = 9001u;
        if (user_syscall(SYS_UDP_BIND, port, 0, 0) != 0) {
            u_puts_color("error: udp bind failed\n", U_COLOR_RED);
            return 1;
        }
        struct UserUDPPacket tx;
        memset(&tx, 0, sizeof(tx));
        tx.ip = (10u) | (0u << 8) | (2u << 16) | (15u << 24); /* 10.0.2.15 */
        tx.src_port = 9000u;
        tx.dst_port = port;
        static const char msg[] = "Hello MariOS_kirisame via RTL8139 UDP!";
        tx.length = (uint16_t)(sizeof(msg) - 1u);
        memcpy(tx.data, msg, tx.length);

        if (user_syscall(SYS_UDP_SEND, (uintptr_t)&tx, 0, 0) != 0) {
            u_puts_color("error: udp send failed\n", U_COLOR_RED);
            (void)user_syscall(SYS_UDP_CLOSE, port, 0, 0);
            return 1;
        }

        struct UserUDPPacket rx;
        int32_t got = user_syscall(SYS_UDP_RECV, port, (uintptr_t)&rx, 0);
        (void)user_syscall(SYS_UDP_CLOSE, port, 0, 0);
        if (got == 1) {
            u_puts_color("UDP SELFTEST PASS! Received from ", U_COLOR_GREEN);
            u_put_ipv4(rx.ip, U_COLOR_CYAN);
            u_putc(':'); u_put_u32(rx.src_port, U_COLOR_YELLOW);
            u_puts(" -> \"");
            u_puts_len((const char *)rx.data, rx.length, U_COLOR_WHITE);
            u_puts("\"\n");
            return 0;
        }
        u_puts_color("UDP SELFTEST FAIL: no packet received\n", U_COLOR_RED);
        return 1;
    }

    if (u_streq(argv[1], "send") && argc >= 5) {
        uint32_t ip = 0, port = 0;
        if (!u_parse_ipv4(argv[2], &ip) || !u_parse_u32(argv[3], &port) || port == 0 || port > 65535u) {
            u_puts_color("error: invalid ip or port\n", U_COLOR_RED);
            return 1;
        }
        struct UserUDPPacket pkt;
        memset(&pkt, 0, sizeof(pkt));
        pkt.ip = ip;
        pkt.src_port = 12345u;
        pkt.dst_port = (uint16_t)port;
        uint32_t pos = 0;
        for (int i = 4; i < argc && pos + 2u < USER_UDP_MAX_PAYLOAD; ++i) {
            if (i > 4) pkt.data[pos++] = ' ';
            uint32_t n = u_strlen(argv[i]);
            if (pos + n > USER_UDP_MAX_PAYLOAD) n = USER_UDP_MAX_PAYLOAD - pos;
            memcpy(pkt.data + pos, argv[i], n);
            pos += n;
        }
        pkt.length = (uint16_t)pos;
        if (user_syscall(SYS_UDP_SEND, (uintptr_t)&pkt, 0, 0) != 0) {
            u_puts_color("error: UDP send failed\n", U_COLOR_RED);
            return 1;
        }
        u_puts_color("UDP sent ", U_COLOR_GREEN);
        u_put_u32(pkt.length, U_COLOR_CYAN);
        u_puts(" bytes to "); u_put_ipv4(ip, U_COLOR_YELLOW);
        u_putc(':'); u_put_u32(port, U_COLOR_YELLOW); u_putc('\n');
        return 0;
    }

    if (u_streq(argv[1], "listen") && argc == 3) {
        uint32_t port = 0;
        if (!u_parse_u32(argv[2], &port) || port == 0 || port > 65535u) return 1;
        if (user_syscall(SYS_UDP_BIND, port, 0, 0) != 0) {
            u_puts_color("error: bind failed\n", U_COLOR_RED);
            return 1;
        }
        u_puts_color("Listening on UDP port ", U_COLOR_YELLOW);
        u_put_u32(port, U_COLOR_CYAN);
        u_puts(" (press Q or Esc to stop)...\n");
        for (;;) {
            struct UserUDPPacket rx;
            if (user_syscall(SYS_UDP_RECV, port, (uintptr_t)&rx, 0) == 1) {
                u_puts_color("[UDP ", U_COLOR_GREEN);
                u_put_ipv4(rx.ip, U_COLOR_CYAN); u_putc(':'); u_put_u32(rx.src_port, U_COLOR_YELLOW);
                u_puts_color("] ", U_COLOR_GREEN);
                u_puts_len((const char *)rx.data, rx.length, U_COLOR_WHITE);
                u_putc('\n');
            }
            struct UserKeyEvent ev;
            if (user_syscall(SYS_READ_KEY, (uintptr_t)&ev, 0, 0) == 1 && ev.pressed &&
                (ev.key == USER_KEY_ESCAPE || ev.character == 'q' || ev.character == 'Q'))
                break;
            (void)user_syscall(SYS_YIELD, 0, 0, 0);
        }
        (void)user_syscall(SYS_UDP_CLOSE, port, 0, 0);
        return 0;
    }

    u_puts_color("error: unknown udp subcommand\n", U_COLOR_RED);
    return 1;
}
