#ifndef _RTL8139_H
#define _RTL8139_H

#include <stdint.h>
#include <stdbool.h>

bool    rtl8139_init(void);
bool    rtl8139_is_present(void);
uint8_t rtl8139_get_irq(void);
void    rtl8139_get_mac(uint8_t mac_out[6]);
bool    rtl8139_send_frame(const void *frame, uint16_t length);
void    rtl8139_poll(void);
void    rtl8139_isr(void);

#endif
