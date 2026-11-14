#include "header/user/syscall.h"
#include "header/memory/paging.h"
#ifndef PROBE_ATTACK
#define PROBE_ATTACK 0
#endif
static void say(const char *s, uint32_t n) { (void)user_syscall(SYS_PUTS, (uintptr_t)s, n, 15); }
#define SAY(s) say(s, sizeof(s) - 1)
static void check(bool condition) {
    if (!condition) { SAY("USER PROBE FAIL\n"); for (;;) __asm__ volatile("pause"); }
}
#if PROBE_ATTACK == 0
static volatile uint32_t data[1536u * 1024u];
#define FS_PROBE_BYTES (1536u * 1024u)
#endif
int main(void) {
    uint16_t cs, ss, ds;
    uint32_t flags;
    __asm__ volatile("mov %%cs,%0" : "=r"(cs));
    __asm__ volatile("mov %%ss,%0" : "=r"(ss));
    __asm__ volatile("mov %%ds,%0" : "=r"(ds));
    __asm__ volatile("pushfl; popl %0" : "=r"(flags));
    check((cs & 3) == 3 && (ss & 3) == 3 && ds == 0x23 && !(flags & 0x3000));
#if PROBE_ATTACK == 1
    SAY("PROBE KERNEL READ\n");
    volatile uint32_t value = *(volatile uint32_t *)0xC0100000;
    (void)value;
    SAY("PROTECTION FAIL\n");
#elif PROBE_ATTACK == 2
    SAY("PROBE PORT IO\n");
    __asm__ volatile("outb %%al, %%dx" : : "a"((uint8_t)0), "d"((uint16_t)0xE9));
    SAY("PROTECTION FAIL\n");
#else
    uint32_t service = 0xFFFFFFFF, b = 0x12345678, c = 0x87654321, d = 0xABCD4321;
    uint32_t source = 0xA55A5AA5, destination = 0x5AA5A55A;
    __asm__ volatile("std; int $0x30; pushfl; popl %[flags]; cld"
                     : "+a"(service), "+b"(b), "+c"(c), "+d"(d),
                       "+S"(source), "+D"(destination), [flags] "=m"(flags) : : "memory", "cc");
    check(service == UINT32_MAX && b == 0x12345678 && c == 0x87654321 && d == 0xABCD4321 &&
          source == 0xA55A5AA5 && destination == 0x5AA5A55A && (flags & 0x600) == 0x600);
    check(SYS_EXIT == 10 && user_syscall(SYS_EXIT, 0, 0, 0) == -1);
    check(user_syscall(0xFFFFFFFF, 0, 0, 0) == -1);
    check(user_syscall(SYS_PUTS, 0xC0100000, 1, 15) == -1);
    check(user_syscall(SYS_PUTS, 0xBFFFFFFF, 2, 15) == -1);
    check(user_syscall(SYS_READ, 0xC0100000, 0, 0) == -1);
    char output[16];
    int8_t status = 0x55;
    struct EXT2DriverRequest request = {.name = "absent", .name_len = 6, .parent_inode = 1,
        .buf = output, .buffer_size = sizeof(output)};
    check(user_syscall(SYS_READ, (uintptr_t)&request, (uintptr_t)&status, 0) == 3 && status == 3);
    check(user_syscall(SYS_READ, (uintptr_t)&request, 0xC0100000, 0) == -1);
    /* Raw binaries omit BSS: the loader must zero all of it before entry. */
    for (uint32_t i = 0; i < sizeof(data) / sizeof(data[0]); ++i) check(data[i] == 0);
    for (uint32_t i = 0; i < sizeof(data) / sizeof(data[0]); ++i) data[i] = i * 37u ^ 0xCAFE1234;
    for (uint32_t n = 0; n < sizeof(data) / sizeof(data[0]); ++n) {
        uint32_t i = sizeof(data) / sizeof(data[0]) - n - 1;
        check(data[i] == (i * 37u ^ 0xCAFE1234));
    }
    /* Cross the single/double-indirect file boundary while user buffers swap.
     * Check the return-code pointer for all four FS syscall services. */
    struct EXT2Inode root;
    request = (struct EXT2DriverRequest){.name = ".", .name_len = 1, .parent_inode = 1,
        .buf = &root, .buffer_size = sizeof(root)};
    status = 0x55;
    check(user_syscall(SYS_READ_DIRECTORY, (uintptr_t)&request, (uintptr_t)&status, 0) == 0 && status == 0);
    check(root.i_mode == EXT2_S_IFDIR);
    request = (struct EXT2DriverRequest){.name = "probe-data", .name_len = 10, .parent_inode = 1,
        .buf = (void *)data, .buffer_size = FS_PROBE_BYTES};
    status = 0x55;
    check(user_syscall(SYS_READ, (uintptr_t)&request, (uintptr_t)&status, 0) == 0 && status == 0);
    const uint8_t *bytes = (const uint8_t *)data;
    for (uint32_t i = 0; i < FS_PROBE_BYTES; ++i) check(bytes[i] == (uint8_t)(i * 37u + 11));
    request.name = "probe-copy";
    status = 0x55;
    check(user_syscall(SYS_WRITE, (uintptr_t)&request, (uintptr_t)&status, 0) == 0 && status == 0);
    request.buf = (uint8_t *)data + sizeof(data) - FS_PROBE_BYTES;
    status = 0x55;
    check(user_syscall(SYS_READ, (uintptr_t)&request, (uintptr_t)&status, 0) == 0 && status == 0);
    bytes = request.buf;
    for (uint32_t i = 0; i < FS_PROBE_BYTES; ++i) check(bytes[i] == (uint8_t)(i * 37u + 11));
    status = 0x55;
    check(user_syscall(SYS_DELETE, (uintptr_t)&request, (uintptr_t)&status, 0) == 0 && status == 0);
    struct PagingStatistics statistics;
    check(user_syscall(SYS_MEMORY_STATS, (uintptr_t)&statistics, 0, 0) == 0);
    check(statistics.memory_bytes <= 8u * 1024 * 1024 && statistics.swap_ins && statistics.swap_outs);
    SAY("USER PROBE PASS\n");
#endif
    for (;;) __asm__ volatile("pause");
}
