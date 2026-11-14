#include "header/driver/cmos.h"
#include "header/cpu/portio.h"
#include <stdbool.h>

#define CMOS_INDEX 0x70u
#define CMOS_DATA 0x71u
#define CMOS_SECONDS 0x00u
#define CMOS_MINUTES 0x02u
#define CMOS_HOURS 0x04u
#define CMOS_STATUS_A 0x0Au
#define CMOS_STATUS_B 0x0Bu

static uint8_t cmos_read(uint8_t reg) {
    out(CMOS_INDEX, reg);
    return in(CMOS_DATA);
}

static uint8_t bcd_to_binary(uint8_t value) {
    return (value & 0x0Fu) + (value >> 4) * 10u;
}

void cmos_read_clock(struct CMOSClockTime *time) {
    uint8_t seconds, minutes, hours, status_b;
    do {
        while (cmos_read(CMOS_STATUS_A) & 0x80u) {}
        seconds = cmos_read(CMOS_SECONDS);
        minutes = cmos_read(CMOS_MINUTES);
        hours = cmos_read(CMOS_HOURS);
        status_b = cmos_read(CMOS_STATUS_B);
    } while (seconds != cmos_read(CMOS_SECONDS));

    bool binary = (status_b & 0x04u) != 0;
    bool hour_24 = (status_b & 0x02u) != 0;
    bool pm = (hours & 0x80u) != 0;
    hours &= 0x7Fu;
    if (!binary) {
        seconds = bcd_to_binary(seconds);
        minutes = bcd_to_binary(minutes);
        hours = bcd_to_binary(hours);
    }
    if (!hour_24) {
        hours %= 12u;
        if (pm) hours += 12u;
    }
    time->hour = hours;
    time->minute = minutes;
    time->second = seconds;
}
