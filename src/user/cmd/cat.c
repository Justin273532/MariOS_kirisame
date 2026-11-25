#include "user/lib/userlib.h"

/*
 * Concatenates and prints file contents from MariFS (or relays piped stdin when
 * invoked with no path arguments) using heap-backed `u_fs_read_all` /
 * `u_read_all_stdin` so arbitrarily sized files and pipelines stream cleanly.
 */
int main(int argc, char **argv) {
    uint32_t cwd = (uint32_t)user_syscall(SYS_GET_CWD, 0, 0, 0);
    if (argc < 2) {
        uint32_t sz = 0;
        uint8_t *in = u_read_all_stdin(&sz);
        if (in && sz > 0) u_puts_len((const char *)in, sz, U_COLOR_WHITE);
        if (in) ufree(in);
        return 0;
    }
    for (int i = 1; i < argc; ++i) {
        uint32_t sz = 0;
        uint8_t *data = u_fs_read_all(cwd, argv[i], &sz);
        if (!data) {
            u_puts_color("error: cannot read file: ", U_COLOR_RED);
            u_puts_color(argv[i], U_COLOR_RED);
            u_putc('\n');
            return 1;
        }
        if (sz > 0) u_puts_len((const char *)data, sz, U_COLOR_WHITE);
        ufree(data);
    }
    return 0;
}
