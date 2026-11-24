#include "user/lib/userlib.h"

int main(int argc, char **argv) {
    for (int i = 1; i < argc; ++i) {
        if (i > 1) u_putc(' ');
        u_puts(argv[i]);
    }
    u_putc('\n');
    return 0;
}
