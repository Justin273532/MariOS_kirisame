#include "header/driver/speaker.h"
#include "header/cpu/portio.h"
#include "header/cpu/interrupt.h"

#define PIT_CH2_DATA 0x42u
#define PIT_CMD_PORT 0x43u
#define SPEAKER_PORT 0x61u

static volatile uint32_t speaker_ticks_left = 0;

void speaker_stop(void) {
    uint8_t tmp = in(SPEAKER_PORT) & 0xFCu;
    out(SPEAKER_PORT, tmp);
    speaker_ticks_left = 0;
}

/*
 * Drives the legacy PC Speaker at `freq_hz` (20..20000 Hz) by programming PIT
 * Channel 2 in Mode 3 square-wave generation and enabling speaker gate bits on
 * port 0x61. Schedules automatic shutoff after `duration_ms` via 100 Hz timer
 * ticks (or plays continuously when `duration_ms == 0`).
 */
void speaker_play_tone(uint32_t freq_hz, uint32_t duration_ms) {
    if (freq_hz < 20u || freq_hz > 20000u) {
        speaker_stop();
        return;
    }
    uint32_t div = PIT_MAX_FREQUENCY / freq_hz;
    if (div == 0) div = 1;
    if (div > 65535u) div = 65535u;

    out(PIT_CMD_PORT, 0xB6u); /* Channel 2, lobyte/hibyte, mode 3 square wave */
    out(PIT_CH2_DATA, (uint8_t)(div & 0xFFu));
    out(PIT_CH2_DATA, (uint8_t)((div >> 8) & 0xFFu));

    uint8_t tmp = in(SPEAKER_PORT);
    if ((tmp & 0x03u) != 0x03u)
        out(SPEAKER_PORT, tmp | 0x03u);

    if (duration_ms > 0) {
        uint32_t ticks = (duration_ms + 9u) / 10u;
        speaker_ticks_left = ticks ? ticks : 1u;
    } else {
        speaker_ticks_left = 0; /* continuous until speaker_stop() */
    }
}

void speaker_tick(void) {
    if (speaker_ticks_left > 0) {
        if (--speaker_ticks_left == 0)
            speaker_stop();
    }
}
