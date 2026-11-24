#ifndef _SPEAKER_H
#define _SPEAKER_H

#include <stdint.h>

void speaker_play_tone(uint32_t freq_hz, uint32_t duration_ms);
void speaker_stop(void);
void speaker_tick(void);

#endif
