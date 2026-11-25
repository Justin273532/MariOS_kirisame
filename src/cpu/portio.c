#include "header/cpu/portio.h"

/*
 * x86 Port-Mapped I/O primitives (`out`/`in`, `out16`/`in16`, `out32`/`in32`).
 * Thin inline-assembly wrappers around `outb/inb`, `outw/inw`, and `outl/inl`
 * used by kernel drivers (PIC, PIT, ATA, VGA/VBE, PS/2, PCI, SB16) to talk to
 * 8-, 16-, and 32-bit hardware registers on the x86 I/O address bus.
 */
void out(uint16_t port, uint8_t data) {
    __asm__ volatile("outb %0, %1" : : "a"(data), "Nd"(port) : "memory");
}

uint8_t in(uint16_t port) {
    uint8_t value;
    __asm__ volatile("inb %1, %0" : "=a"(value) : "Nd"(port) : "memory");
    return value;
}

void out16(uint16_t port, uint16_t data) {
    __asm__ volatile("outw %0, %1" : : "a"(data), "Nd"(port) : "memory");
}

uint16_t in16(uint16_t port) {
    uint16_t value;
    __asm__ volatile("inw %1, %0" : "=a"(value) : "Nd"(port) : "memory");
    return value;
}

void out32(uint16_t port, uint32_t data) {
    __asm__ volatile("outl %0, %1" : : "a"(data), "Nd"(port) : "memory");
}

uint32_t in32(uint16_t port) {
    uint32_t value;
    __asm__ volatile("inl %1, %0" : "=a"(value) : "Nd"(port) : "memory");
    return value;
}
