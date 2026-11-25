#include "header/driver/cmos.h"
#include "header/cpu/portio.h"
#include <stdbool.h>

static uint8_t cmos_read_register(uint8_t reg) {
    out(CMOS_ADDRESS_PORT, reg & 0x7Fu);
    return in(CMOS_DATA_PORT);
}

static bool cmos_update_in_progress(void) {
    return (cmos_read_register(CMOS_REG_STATUS_A) & 0x80u) != 0;
}

static uint8_t bcd_to_binary(uint8_t value) {
    return (uint8_t)(((value >> 4) * 10u) + (value & 0x0Fu));
}

/*
 * Reads the current wall-clock date and time from the x86 CMOS Real-Time Clock
 * (ports 0x70/0x71). Spins past Update-In-Progress and repeats until two
 * consecutive snapshots match to prevent rollover tearing, then converts BCD
 * and 12-hour AM/PM fields (based on Status Register B) into 24-hour binary.
 */
void cmos_read_time(struct CMOSTime *time) {
    if (!time) return;

    uint8_t sec, min, hour, day, month, year;
    uint8_t last_sec, last_min, last_hour, last_day, last_month, last_year;

    for (uint32_t g = 0; g < 100000u && cmos_update_in_progress(); ++g) {}
    sec   = cmos_read_register(CMOS_REG_SECONDS);
    min   = cmos_read_register(CMOS_REG_MINUTES);
    hour  = cmos_read_register(CMOS_REG_HOURS);
    day   = cmos_read_register(CMOS_REG_DAY);
    month = cmos_read_register(CMOS_REG_MONTH);
    year  = cmos_read_register(CMOS_REG_YEAR);

    /* Repeat until two consecutive reads match to avoid RTC rollover tearing. */
    for (uint32_t attempt = 0; attempt < 16u; ++attempt) {
        last_sec   = sec;
        last_min   = min;
        last_hour  = hour;
        last_day   = day;
        last_month = month;
        last_year  = year;

        for (uint32_t g = 0; g < 100000u && cmos_update_in_progress(); ++g) {}
        sec   = cmos_read_register(CMOS_REG_SECONDS);
        min   = cmos_read_register(CMOS_REG_MINUTES);
        hour  = cmos_read_register(CMOS_REG_HOURS);
        day   = cmos_read_register(CMOS_REG_DAY);
        month = cmos_read_register(CMOS_REG_MONTH);
        year  = cmos_read_register(CMOS_REG_YEAR);
        if (sec == last_sec && min == last_min && hour == last_hour &&
            day == last_day && month == last_month && year == last_year)
            break;
    }

    uint8_t status_b = cmos_read_register(CMOS_REG_STATUS_B);
    bool is_pm = (hour & 0x80u) != 0;
    hour &= 0x7Fu;

    if (!(status_b & 0x04u)) {
        sec   = bcd_to_binary(sec);
        min   = bcd_to_binary(min);
        hour  = bcd_to_binary(hour);
        day   = bcd_to_binary(day);
        month = bcd_to_binary(month);
        year  = bcd_to_binary(year);
    }

    if (!(status_b & 0x02u)) {
        if (is_pm) {
            hour = (uint8_t)((hour % 12u) + 12u);
        } else if (hour == 12u) {
            hour = 0u;
        }
    }

    time->second = sec;
    time->minute = min;
    time->hour   = hour;
    time->day    = day;
    time->month  = month;
    time->year   = (uint16_t)(2000u + year);
}
