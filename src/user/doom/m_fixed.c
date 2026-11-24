#include "stdlib.h"
#include "doomtype.h"
#include "i_system.h"
#include "m_fixed.h"

/* Fast hardware x86 32x32->64 fixed-point multiply for >20 FPS DOOM in QEMU TCG */
fixed_t FixedMul(fixed_t a, fixed_t b) {
    fixed_t res;
    __asm__("imull %2; shrdl $16, %%edx, %%eax"
            : "=a"(res)
            : "a"(a), "rm"(b)
            : "edx", "cc");
    return res;
}

/* Safe hardware x86 64/32 fixed-point divide (unsigned guard prevents INT_MIN overflow #DE!) */
fixed_t FixedDiv(fixed_t a, fixed_t b) {
    uint32_t ua = (a < 0) ? (uint32_t)(-(int64_t)a) : (uint32_t)a;
    uint32_t ub = (b < 0) ? (uint32_t)(-(int64_t)b) : (uint32_t)b;
    if ((ua >> 14) >= ub) {
        return (a ^ b) < 0 ? INT_MIN : INT_MAX;
    }
    int32_t lo = a << 16;
    int32_t hi = a >> 16;
    fixed_t res;
    __asm__("idivl %3"
            : "=a"(res), "+d"(hi)
            : "a"(lo), "rm"(b)
            : "cc");
    return res;
}
