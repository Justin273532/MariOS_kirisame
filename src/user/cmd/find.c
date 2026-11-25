#include "user/lib/userlib.h"

/*
 * Searches the entire MariFS volume for all entries matching `<name>` via the
 * kernel's O(log N) B+ Tree index (`SYS_FS_BTREE_FIND`). Prints every matching
 * absolute path and, with `-v`, reports match count, B+ Tree hops, and height.
 */
int main(int argc, char **argv) {
    bool verbose = false;
    const char *query = NULL;
    for (int i = 1; i < argc; ++i) {
        if (u_streq(argv[i], "-v")) verbose = true;
        else query = argv[i];
    }
    if (!query || !query[0]) {
        u_puts_color("usage: find [-v] <name>\n", U_COLOR_RED);
        return 1;
    }

    /* Accelerated O(log N) lookup via MariFS B+ Tree index! */
    struct UserBTreeFindResult *res = (struct UserBTreeFindResult *)ucalloc(1, sizeof(*res));
    if (!res) return 1;
    int32_t cnt = user_syscall(SYS_FS_BTREE_FIND, (uintptr_t)query, u_strlen(query), (uintptr_t)res);
    if (cnt < 0) {
        u_puts_color("error: B+ tree find failed\n", U_COLOR_RED);
        ufree(res);
        return 1;
    }
    for (uint32_t i = 0; i < res->count; ++i) {
        u_puts(res->paths[i]);
        u_putc('\n');
    }
    if (verbose) {
        u_puts_color("[B+ Tree Index] matches=", U_COLOR_YELLOW);
        u_put_u32(res->count, U_COLOR_GREEN);
        u_puts_color(" hops=", U_COLOR_YELLOW);
        u_put_u32(res->btree_hops, U_COLOR_CYAN);
        u_puts_color(" height=", U_COLOR_YELLOW);
        u_put_u32(res->btree_height, U_COLOR_CYAN);
        u_putc('\n');
    }
    ufree(res);
    return 0;
}
