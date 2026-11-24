#include "header/user/syscall.h"

int main(void) {
    static const char msg[] = "Hello World!\n";
    (void)user_syscall(SYS_PUTS, (uintptr_t)msg, sizeof(msg) - 1u, 15u);
    return 0;
}
