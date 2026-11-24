#ifndef _KERNEL_TEST_SUPPORT_H
#define _KERNEL_TEST_SUPPORT_H
#include <stdint.h>
#include <stdbool.h>
#include "header/cpu/portio.h"
#include "header/cpu/gdt.h"
#include "header/cpu/idt.h"
#include "header/cpu/interrupt.h"
#include "header/driver/framebuffer.h"
#include "header/driver/keyboard.h"
#include "header/driver/disk.h"
#include "header/filesystem/ext2.h"
#include "header/stdlib/string.h"

static void log_line(const char *text) {
    while (*text) out(0xE9, *text++);
    out(0xE9, '\n');
}

static uint32_t checks;

static void finish(bool success) {
    char digits[11];
    uint32_t count = checks, length = 0;
    do { digits[length++] = '0' + count % 10; count /= 10; } while (count);
    log_line("ASSERTIONS:");
    while (length) out(0xE9, digits[--length]);
    out(0xE9, '\n');
    log_line(success ? "TEST PASS" : "TEST FAIL");
    out16(0xF4, success ? 0x10 : 0x11);
    for (;;) __asm__ volatile("cli; hlt");
}

static void require(bool condition, const char *name) {
    ++checks;
    if (!condition) {
        log_line(name);
        finish(false);
    }
}


#endif
