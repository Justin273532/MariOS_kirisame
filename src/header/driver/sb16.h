#ifndef _SB16_H
#define _SB16_H

#include <stdint.h>
#include <stdbool.h>

bool     sb16_init(void);
bool     sb16_is_present(void);
bool     sb16_start(uint32_t sample_rate);
void     sb16_stop(void);
uint32_t sb16_write_pcm(const uint8_t *samples, uint32_t length);
uint32_t sb16_queued_bytes(void);
void     sb16_isr(void);

#endif
