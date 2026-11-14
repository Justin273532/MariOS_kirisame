#include "header/user/syscall.h"

#define CLOCK_ROW 0u
#define CLOCK_COLUMN 71u
#define CLOCK_COLOR 0x0Eu

static void display_two_digits(uint32_t column, uint8_t value) {
    (void)user_syscall(SYS_PUTCHAR_AT, (CLOCK_ROW << 8) | column,
                       '0' + value / 10u, CLOCK_COLOR);
    (void)user_syscall(SYS_PUTCHAR_AT, (CLOCK_ROW << 8) | (column + 1),
                       '0' + value % 10u, CLOCK_COLOR);
}

int main(void) {
    struct UserClockTime previous = {0xFFu, 0xFFu, 0xFFu};
    for (;;) {
        struct UserClockTime time;
        if (user_syscall(SYS_CLOCK_GET_TIME, (uintptr_t)&time, 0, 0) != 0) continue;
        if (time.hour == previous.hour && time.minute == previous.minute &&
            time.second == previous.second) continue;

        display_two_digits(CLOCK_COLUMN, time.hour);
        (void)user_syscall(SYS_PUTCHAR_AT, (CLOCK_ROW << 8) | (CLOCK_COLUMN + 2), ':', CLOCK_COLOR);
        display_two_digits(CLOCK_COLUMN + 3, time.minute);
        (void)user_syscall(SYS_PUTCHAR_AT, (CLOCK_ROW << 8) | (CLOCK_COLUMN + 5), ':', CLOCK_COLOR);
        display_two_digits(CLOCK_COLUMN + 6, time.second);
        previous = time;
    }
}
