#include "user/lib/userlib.h"

static const uint32_t ro_guard[16] = {
    0x4D415249u, 0x4F533236u, 0xDEADBEEFu, 0xCAFEBABEu
};

/*
 * Hardware memory-protection self-test for MXEF executables. Reads a constant
 * array placed in `.rodata` (mapped Read-Only with `PTE.RW=0` and `CR0.WP=1`)
 * and intentionally attempts an illegal write; the CPU must raise `#PF` (0x0E)
 * and terminate only `rotest` without crashing the shell or kernel.
 */
int main(int argc, char **argv) {
    (void)argc; (void)argv;
    u_puts_color("[MXEF Protection Test] Reading .rodata @ ", U_COLOR_YELLOW);
    u_put_hex((uint32_t)(uintptr_t)ro_guard, U_COLOR_CYAN);
    u_puts(" = ");
    u_put_hex(ro_guard[0], U_COLOR_GREEN);
    u_puts("\nAttempting illegal write to .rodata (must fault #PF 0x0E and kill only rotest)...\n");

    volatile uint32_t *evil = (volatile uint32_t *)(uintptr_t)ro_guard;
    *evil = 0x12345678u;

    /* Must NEVER reach here if hardware page protection works! */
    u_puts_color("PROTECTION FAIL: .rodata was writable!\n", U_COLOR_RED);
    return 1;
}
