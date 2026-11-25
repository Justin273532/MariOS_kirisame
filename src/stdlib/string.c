#include <stdint.h>
#include <stddef.h>
#include "header/stdlib/string.h"

typedef uint32_t __attribute__((may_alias, aligned(1))) unaligned_u32;

/*
 * Fills `n` bytes starting at `s` with byte value `c`.
 * Broadcasts the byte across a 32-bit word (`c * 0x01010101`) and uses x86
 * `rep stosl` to write 4 bytes at a time, then `rep stosb` for the final 0..3 bytes.
 */
void* memset(void *s, int c, size_t n) {
    uint8_t byte = (uint8_t)c;
    uint32_t fill = (uint32_t)byte * 0x01010101u;
    uint32_t dwords = (uint32_t)(n >> 2);
    uint32_t rem    = (uint32_t)(n & 3u);
    void *d = s;
    __asm__ volatile(
        "cld\n\t"
        "rep stosl\n\t"
        "movl %3, %%ecx\n\t"
        "rep stosb"
        : "+D"(d), "+c"(dwords)
        : "a"(fill), "r"(rem)
        : "memory"
    );
    return s;
}

/*
 * Copies `n` non-overlapping bytes from `src` to `dest`.
 * Uses forward x86 string instructions (`cld; rep movsl` for 32-bit words, then
 * `rep movsb` for trailing bytes) to keep framebuffer and I/O copies fast.
 */
void* memcpy(void* restrict dest, const void* restrict src, size_t n) {
    uint32_t dwords = (uint32_t)(n >> 2);
    uint32_t rem    = (uint32_t)(n & 3u);
    void *d = dest;
    const void *s = src;
    __asm__ volatile(
        "cld\n\t"
        "rep movsl\n\t"
        "movl %3, %%ecx\n\t"
        "rep movsb"
        : "+D"(d), "+S"(s), "+c"(dwords)
        : "r"(rem)
        : "memory"
    );
    return dest;
}

int memcmp(const void *s1, const void *s2, size_t n) {
    const uint8_t *buf1 = (const uint8_t*) s1;
    const uint8_t *buf2 = (const uint8_t*) s2;
    for (size_t i = 0; i < n; i++) {
        if (buf1[i] < buf2[i])
            return -1;
        else if (buf1[i] > buf2[i])
            return 1;
    }

    return 0;
}

/*
 * Copies `n` bytes from `src` to `dest` safely even when both regions overlap.
 * Takes the fast forward `rep movsl`/`rep movsb` path when `dest` does not lie
 * inside `[src, src+n)`, and walks backward in 4-byte then 1-byte steps otherwise.
 */
void *memmove(void *dest, const void *src, size_t n) {
    uint8_t *dstbuf       = (uint8_t*) dest;
    const uint8_t *srcbuf = (const uint8_t*) src;
    if (dstbuf == srcbuf || n == 0)
        return dest;
    if (dstbuf < srcbuf || dstbuf >= srcbuf + n) {
        uint32_t dwords = (uint32_t)(n >> 2);
        uint32_t rem    = (uint32_t)(n & 3u);
        void *d = dstbuf;
        const void *s = srcbuf;
        __asm__ volatile(
            "cld\n\t"
            "rep movsl\n\t"
            "movl %3, %%ecx\n\t"
            "rep movsb"
            : "+D"(d), "+S"(s), "+c"(dwords)
            : "r"(rem)
            : "memory"
        );
        return dest;
    }
    while (n >= 4u) {
        n -= 4u;
        *(unaligned_u32 *)(dstbuf + n) = *(const unaligned_u32 *)(srcbuf + n);
    }
    while (n != 0) {
        --n;
        dstbuf[n] = srcbuf[n];
    }

    return dest;
}