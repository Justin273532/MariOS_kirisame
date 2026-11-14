#ifndef _USER_SYSCALL_H
#define _USER_SYSCALL_H
#include <stdint.h>
#include "header/filesystem/ext2.h"
/* eax service, ebx/ecx/edx arguments, int 0x30.
 * FS services also write the optional int8_t return-code pointer in ecx.
 * All services return their result in eax; unknown/invalid requests return -1. */
enum SyscallService {
    SYS_READ, SYS_READ_DIRECTORY, SYS_WRITE, SYS_DELETE, SYS_GETCHAR,
    SYS_PUTCHAR, SYS_PUTS, SYS_KEYBOARD_ACTIVATE, SYS_LIST, SYS_LOOKUP,
    /* Service 10 is reserved for process exit; not implemented in M3. */
    SYS_EXIT = 10, SYS_MOVE = 11, SYS_MEMORY_STATS = 12
};
#define USER_IMAGE_BASE 0x00400000u
/* A headerless image has no BSS size metadata. M3 supplies this fixed window. */
#define USER_IMAGE_LIMIT 0x01000000u
#define USER_FILE_MAX_SIZE 0x00100000u
#define USER_STACK_TOP 0xBFFFF000u
#define USER_STACK_PAGES 16u
#ifndef USER_PROGRAM
uint32_t syscall_dispatch(uint32_t service, uint32_t ebx, uint32_t ecx, uint32_t edx);
bool user_launch_shell(void);
#else
static inline int32_t user_syscall(uint32_t service, uintptr_t b, uintptr_t c, uintptr_t d) {
    __asm__ volatile("int $0x30" : "+a"(service) : "b"(b), "c"(c), "d"(d) : "memory", "cc");
    return (int32_t)service;
}
#endif
#endif
