#ifndef _PORTIO_H
#define _PORTIO_H
#include <stdint.h>
/* Book 1.1: byte-sized port output/input. */
void out(uint16_t port, uint8_t data);
uint8_t in(uint16_t port);
/* Book 2.1: word-sized port output/input for ATA data transfers. */
void out16(uint16_t port, uint16_t data);
uint16_t in16(uint16_t port);
#endif
