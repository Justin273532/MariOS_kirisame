#ifndef _NET_H
#define _NET_H

#include <stdint.h>
#include <stdbool.h>
#include "header/user/syscall.h"

void net_init(void);
void net_poll(void);
void net_handle_rx_frame(const uint8_t *frame, uint16_t length);
void net_get_info(struct UserNetInfo *out);

bool net_udp_bind(uint16_t port);
bool net_udp_close(uint16_t port);
bool net_udp_send(uint32_t dst_ip_be, uint16_t src_port, uint16_t dst_port,
                  const void *payload, uint16_t length);
int32_t net_udp_recv(uint16_t port, struct UserUDPPacket *out_pkt);

#endif
