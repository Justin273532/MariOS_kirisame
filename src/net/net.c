#include "header/net/net.h"
#include "header/driver/rtl8139.h"
#include "header/cpu/interrupt.h"
#include "header/stdlib/string.h"

#define ETH_TYPE_ARP  0x0806u
#define ETH_TYPE_IPV4 0x0800u
#define IP_PROTO_ICMP 1u
#define IP_PROTO_UDP  17u

#define ARP_TABLE_SIZE 16u
#define UDP_MAX_SOCKETS 8u
#define UDP_QUEUE_DEPTH 8u

static inline uint16_t htons(uint16_t v) { return (uint16_t)((v >> 8) | (v << 8)); }
static inline uint16_t ntohs(uint16_t v) { return htons(v); }
static inline uint32_t htonl(uint32_t v) {
    return ((v & 0xFFu) << 24) | ((v & 0xFF00u) << 8) |
           ((v & 0xFF0000u) >> 8) | ((v >> 24) & 0xFFu);
}

#define IPV4_BE(a,b,c,d) (((uint32_t)(a)) | ((uint32_t)(b) << 8) | ((uint32_t)(c) << 16) | ((uint32_t)(d) << 24))

struct EthHeader {
    uint8_t  dst[6];
    uint8_t  src[6];
    uint16_t ethertype;
} __attribute__((packed));

struct ARPPacket {
    uint16_t htype, ptype;
    uint8_t  hlen, plen;
    uint16_t oper;
    uint8_t  sha[6];
    uint32_t spa;
    uint8_t  tha[6];
    uint32_t tpa;
} __attribute__((packed));

struct IPv4Header {
    uint8_t  ver_ihl;
    uint8_t  tos;
    uint16_t total_len;
    uint16_t id;
    uint16_t frag_off;
    uint8_t  ttl;
    uint8_t  protocol;
    uint16_t checksum;
    uint32_t src_ip;
    uint32_t dst_ip;
} __attribute__((packed));

struct UDPHeader {
    uint16_t src_port;
    uint16_t dst_port;
    uint16_t length;
    uint16_t checksum;
} __attribute__((packed));

struct ARPEntry {
    bool     valid;
    uint32_t ip;
    uint8_t  mac[6];
};

struct UDPSocket {
    bool                 bound;
    uint16_t             port;
    uint8_t              head;
    uint8_t              tail;
    uint8_t              count;
    struct UserUDPPacket queue[UDP_QUEUE_DEPTH];
};

static uint8_t  my_mac[6];
static uint32_t my_ip      = IPV4_BE(10, 0, 2, 15);
static uint32_t my_netmask = IPV4_BE(255, 255, 255, 0);
static uint32_t my_gateway = IPV4_BE(10, 0, 2, 2);
static uint16_t ip_id_seq  = 1;

static uint32_t stat_tx = 0, stat_rx = 0, stat_udp_tx = 0, stat_udp_rx = 0;
static struct ARPEntry  arp_table[ARP_TABLE_SIZE];
static struct UDPSocket udp_sockets[UDP_MAX_SOCKETS];

/*
 * ipv4_checksum: Computes the standard RFC 1071 16-bit one's-complement internet
 * checksum over `buf` (returns network byte order).
 */
static uint16_t ipv4_checksum(const void *buf, uint32_t len) {
    const uint8_t *p = (const uint8_t *)buf;
    uint32_t sum = 0;
    for (uint32_t i = 0; i + 1u < len; i += 2u)
        sum += ((uint32_t)p[i] << 8) | p[i + 1u];
    if (len & 1u)
        sum += (uint32_t)p[len - 1u] << 8;
    while (sum >> 16)
        sum = (sum & 0xFFFFu) + (sum >> 16);
    return htons((uint16_t)(~sum));
}

static void arp_put(uint32_t ip, const uint8_t mac[6]) {
    for (uint32_t i = 0; i < ARP_TABLE_SIZE; ++i) {
        if (arp_table[i].valid && arp_table[i].ip == ip) {
            memcpy(arp_table[i].mac, mac, 6u);
            return;
        }
    }
    for (uint32_t i = 0; i < ARP_TABLE_SIZE; ++i) {
        if (!arp_table[i].valid) {
            arp_table[i].valid = true;
            arp_table[i].ip = ip;
            memcpy(arp_table[i].mac, mac, 6u);
            return;
        }
    }
    arp_table[0].ip = ip;
    memcpy(arp_table[0].mac, mac, 6u);
}

static bool arp_lookup(uint32_t ip, uint8_t mac_out[6]) {
    for (uint32_t i = 0; i < ARP_TABLE_SIZE; ++i) {
        if (arp_table[i].valid && arp_table[i].ip == ip) {
            memcpy(mac_out, arp_table[i].mac, 6u);
            return true;
        }
    }
    return false;
}

/*
 * Builds and transmits an Ethernet-framed ARP packet (request when `oper == 1`,
 * reply when `oper == 2`) advertising our MAC and IPv4 address. Used both at
 * boot to prime the gateway's ARP entry and on demand before sending IPv4/UDP
 * packets to an unresolved next-hop IP.
 */
static void send_arp_packet(uint16_t oper, const uint8_t dst_mac[6], uint32_t dst_ip) {
    uint8_t frame[sizeof(struct EthHeader) + sizeof(struct ARPPacket)];
    struct EthHeader *eth = (struct EthHeader *)frame;
    struct ARPPacket *arp = (struct ARPPacket *)(frame + sizeof(struct EthHeader));
    memcpy(eth->dst, dst_mac, 6u);
    memcpy(eth->src, my_mac, 6u);
    eth->ethertype = htons(ETH_TYPE_ARP);

    arp->htype = htons(1u);
    arp->ptype = htons(ETH_TYPE_IPV4);
    arp->hlen = 6u;
    arp->plen = 4u;
    arp->oper = htons(oper);
    memcpy(arp->sha, my_mac, 6u);
    arp->spa = my_ip;
    memcpy(arp->tha, oper == 1u ? (const uint8_t *)"\0\0\0\0\0\0" : dst_mac, 6u);
    arp->tpa = dst_ip;

    if (rtl8139_send_frame(frame, sizeof(frame)))
        ++stat_tx;
}

/*
 * Delivers an incoming or loopback UDP datagram into the circular receive queue
 * of the local socket bound to `dst_port`. Truncates oversized payloads to
 * `USER_UDP_MAX_PAYLOAD` and silently drops packets if the port is unbound or
 * its 8-packet queue is full.
 */
static void deliver_udp_local(uint32_t src_ip, uint16_t src_port, uint16_t dst_port,
                              const uint8_t *payload, uint16_t length) {
    if (length > USER_UDP_MAX_PAYLOAD) length = USER_UDP_MAX_PAYLOAD;
    for (uint32_t i = 0; i < UDP_MAX_SOCKETS; ++i) {
        struct UDPSocket *s = &udp_sockets[i];
        if (!s->bound || s->port != dst_port) continue;
        if (s->count < UDP_QUEUE_DEPTH) {
            struct UserUDPPacket *q = &s->queue[s->head];
            q->ip = src_ip;
            q->src_port = src_port;
            q->dst_port = dst_port;
            q->length = length;
            memcpy(q->data, payload, length);
            s->head = (uint8_t)((s->head + 1u) % UDP_QUEUE_DEPTH);
            s->count++;
            ++stat_udp_rx;
        }
        return;
    }
}

void net_init(void) {
    memset(arp_table, 0, sizeof(arp_table));
    memset(udp_sockets, 0, sizeof(udp_sockets));
    stat_tx = stat_rx = stat_udp_tx = stat_udp_rx = 0;
    if (rtl8139_init()) {
        rtl8139_get_mac(my_mac);
        static const uint8_t bcast[6] = {0xFF,0xFF,0xFF,0xFF,0xFF,0xFF};
        send_arp_packet(1u, bcast, my_gateway);
    }
}

void net_poll(void) {
    rtl8139_poll();
}

/*
 * net_handle_rx_frame: Ingress Ethernet frame dispatcher called by RTL8139.
 * Parses EtherType: updates the ARP cache and answers ARP requests for `my_ip`,
 * or validates IPv4 headers and routes ICMP echo (ping) and UDP datagrams.
 */
void net_handle_rx_frame(const uint8_t *frame, uint16_t length) {
    if (!frame || length < sizeof(struct EthHeader)) return;
    ++stat_rx;
    const struct EthHeader *eth = (const struct EthHeader *)frame;
    uint16_t etype = ntohs(eth->ethertype);
    const uint8_t *body = frame + sizeof(struct EthHeader);
    uint16_t body_len = (uint16_t)(length - sizeof(struct EthHeader));

    if (etype == ETH_TYPE_ARP && body_len >= sizeof(struct ARPPacket)) {
        const struct ARPPacket *arp = (const struct ARPPacket *)body;
        if (ntohs(arp->htype) == 1u && ntohs(arp->ptype) == ETH_TYPE_IPV4) {
            arp_put(arp->spa, arp->sha);
            if (ntohs(arp->oper) == 1u && arp->tpa == my_ip)
                send_arp_packet(2u, arp->sha, arp->spa);
        }
        return;
    }

    if (etype == ETH_TYPE_IPV4 && body_len >= sizeof(struct IPv4Header)) {
        const struct IPv4Header *ip = (const struct IPv4Header *)body;
        uint8_t ihl = (uint8_t)((ip->ver_ihl & 0x0Fu) * 4u);
        if ((ip->ver_ihl >> 4) != 4u || ihl < 20u || ihl > body_len) return;
        arp_put(ip->src_ip, eth->src);

        uint16_t total_len = ntohs(ip->total_len);
        if (total_len > body_len) total_len = body_len;
        if (total_len < ihl) return;
        const uint8_t *l4 = body + ihl;
        uint16_t l4_len = (uint16_t)(total_len - ihl);

        if (ip->protocol == IP_PROTO_UDP && l4_len >= sizeof(struct UDPHeader)) {
            const struct UDPHeader *udp = (const struct UDPHeader *)l4;
            uint16_t ulen = ntohs(udp->length);
            if (ulen >= sizeof(struct UDPHeader) && ulen <= l4_len) {
                deliver_udp_local(ip->src_ip, ntohs(udp->src_port), ntohs(udp->dst_port),
                                  l4 + sizeof(struct UDPHeader),
                                  (uint16_t)(ulen - sizeof(struct UDPHeader)));
            }
        } else if (ip->protocol == IP_PROTO_ICMP && l4_len >= 8u && l4[0] == 8u) {
            /* Respond to ICMP Echo Request (ping) */
            uint8_t reply[1500];
            uint16_t flen = (uint16_t)(sizeof(struct EthHeader) + sizeof(struct IPv4Header) + l4_len);
            if (flen <= sizeof(reply)) {
                struct EthHeader *reth = (struct EthHeader *)reply;
                struct IPv4Header *rip = (struct IPv4Header *)(reply + sizeof(struct EthHeader));
                uint8_t *ricmp = reply + sizeof(struct EthHeader) + sizeof(struct IPv4Header);
                memcpy(reth->dst, eth->src, 6u);
                memcpy(reth->src, my_mac, 6u);
                reth->ethertype = htons(ETH_TYPE_IPV4);

                rip->ver_ihl = 0x45u;
                rip->tos = 0;
                rip->total_len = htons((uint16_t)(sizeof(struct IPv4Header) + l4_len));
                rip->id = htons(ip_id_seq++);
                rip->frag_off = 0;
                rip->ttl = 64u;
                rip->protocol = IP_PROTO_ICMP;
                rip->checksum = 0;
                rip->src_ip = my_ip;
                rip->dst_ip = ip->src_ip;
                rip->checksum = ipv4_checksum(rip, sizeof(struct IPv4Header));

                memcpy(ricmp, l4, l4_len);
                ricmp[0] = 0; /* Echo Reply */
                ricmp[2] = 0; ricmp[3] = 0;
                uint16_t cs = ipv4_checksum(ricmp, l4_len);
                ricmp[2] = (uint8_t)(cs & 0xFFu);
                ricmp[3] = (uint8_t)(cs >> 8);
                if (rtl8139_send_frame(reply, flen)) ++stat_tx;
            }
        }
    }
}

void net_get_info(struct UserNetInfo *out) {
    if (!out) return;
    memset(out, 0, sizeof(*out));
    out->present = rtl8139_is_present() ? 1u : 0u;
    memcpy(out->mac, my_mac, 6u);
    out->ip = my_ip;
    out->gateway = my_gateway;
    out->netmask = my_netmask;
    out->tx_packets = stat_tx;
    out->rx_packets = stat_rx;
    out->udp_tx = stat_udp_tx;
    out->udp_rx = stat_udp_rx;
}

bool net_udp_bind(uint16_t port) {
    if (port == 0) return false;
    for (uint32_t i = 0; i < UDP_MAX_SOCKETS; ++i) {
        if (udp_sockets[i].bound && udp_sockets[i].port == port)
            return true;
    }
    for (uint32_t i = 0; i < UDP_MAX_SOCKETS; ++i) {
        if (!udp_sockets[i].bound) {
            memset(&udp_sockets[i], 0, sizeof(udp_sockets[i]));
            udp_sockets[i].bound = true;
            udp_sockets[i].port = port;
            return true;
        }
    }
    return false;
}

bool net_udp_close(uint16_t port) {
    for (uint32_t i = 0; i < UDP_MAX_SOCKETS; ++i) {
        if (udp_sockets[i].bound && udp_sockets[i].port == port) {
            udp_sockets[i].bound = false;
            return true;
        }
    }
    return false;
}

/*
 * Sends a UDP datagram to `dst_ip_be:dst_port`. Short-circuits loopback traffic
 * (127.0.0.1 or own IP) directly to local sockets; for remote hosts, selects the
 * next-hop (direct subnet or gateway), resolves its MAC via ARP with short
 * polling, builds Ethernet + IPv4 (checksummed) + UDP headers, and transmits.
 */
bool net_udp_send(uint32_t dst_ip_be, uint16_t src_port, uint16_t dst_port,
                  const void *payload, uint16_t length) {
    if (!payload || length > USER_UDP_MAX_PAYLOAD) return false;
    ++stat_udp_tx;

    /* Local loopback (127.0.0.1 or own IP 10.0.2.15) delivers directly without ARP spin */
    if (dst_ip_be == IPV4_BE(127, 0, 0, 1) || dst_ip_be == my_ip) {
        deliver_udp_local(my_ip, src_port, dst_port, (const uint8_t *)payload, length);
        return true;
    }

    if (!rtl8139_is_present()) return false;

    uint32_t next_hop = ((dst_ip_be & my_netmask) == (my_ip & my_netmask)) ? dst_ip_be : my_gateway;
    uint8_t dst_mac[6] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
    if (dst_ip_be != 0xFFFFFFFFu && !arp_lookup(next_hop, dst_mac)) {
        static const uint8_t bcast[6] = {0xFF,0xFF,0xFF,0xFF,0xFF,0xFF};
        send_arp_packet(1u, bcast, next_hop);
        for (uint32_t w = 0; w < 20000u; ++w) {
            rtl8139_poll();
            if (arp_lookup(next_hop, dst_mac)) break;
        }
    }

    uint8_t frame[sizeof(struct EthHeader) + sizeof(struct IPv4Header) + sizeof(struct UDPHeader) + USER_UDP_MAX_PAYLOAD];
    struct EthHeader  *eth = (struct EthHeader *)frame;
    struct IPv4Header *ip  = (struct IPv4Header *)(frame + sizeof(struct EthHeader));
    struct UDPHeader  *udp = (struct UDPHeader *)((uint8_t *)ip + sizeof(struct IPv4Header));
    uint8_t           *dat = (uint8_t *)udp + sizeof(struct UDPHeader);

    memcpy(eth->dst, dst_mac, 6u);
    memcpy(eth->src, my_mac, 6u);
    eth->ethertype = htons(ETH_TYPE_IPV4);

    uint16_t udp_len = (uint16_t)(sizeof(struct UDPHeader) + length);
    uint16_t ip_len  = (uint16_t)(sizeof(struct IPv4Header) + udp_len);
    ip->ver_ihl  = 0x45u;
    ip->tos      = 0;
    ip->total_len = htons(ip_len);
    ip->id       = htons(ip_id_seq++);
    ip->frag_off = 0;
    ip->ttl      = 64u;
    ip->protocol = IP_PROTO_UDP;
    ip->checksum = 0;
    ip->src_ip   = my_ip;
    ip->dst_ip   = dst_ip_be;
    ip->checksum = ipv4_checksum(ip, sizeof(struct IPv4Header));

    udp->src_port = htons(src_port);
    udp->dst_port = htons(dst_port);
    udp->length   = htons(udp_len);
    udp->checksum = 0; /* Optional for IPv4 UDP */
    memcpy(dat, payload, length);

    uint16_t total_frame = (uint16_t)(sizeof(struct EthHeader) + ip_len);
    bool ok = rtl8139_send_frame(frame, total_frame);
    if (ok) ++stat_tx;
    return ok;
}

int32_t net_udp_recv(uint16_t port, struct UserUDPPacket *out_pkt) {
    if (!out_pkt) return -1;
    net_poll();
    for (uint32_t i = 0; i < UDP_MAX_SOCKETS; ++i) {
        struct UDPSocket *s = &udp_sockets[i];
        if (!s->bound || s->port != port) continue;
        if (s->count == 0) return 0;
        *out_pkt = s->queue[s->tail];
        s->tail = (uint8_t)((s->tail + 1u) % UDP_QUEUE_DEPTH);
        s->count--;
        return 1;
    }
    return -1;
}
