#ifndef _MXEF_H
#define _MXEF_H

#include <stdint.h>

/* ============================================================================
 *  MXEF: MariOS Simple Executable Format (Page-Aligned Section Protection)
 *  Sections (.text, .rodata, .data, .bss) aligned to 4 KiB (multiple of 2 KiB)
 *  with hardware Read-Only protection on .text and .rodata!
 * ============================================================================ */
#define MXEF_MAGIC           0x4645584Du /* "MXEF" */
#define MXEF_VERSION         1u
#define MXEF_MAX_SECTIONS    4u
#define MXEF_SECTION_ALIGN   0x1000u     /* 4096 B (2x 2 KiB, hardware x86 page size) */

#define MXEF_FLAG_READ       (1u << 0)
#define MXEF_FLAG_WRITE      (1u << 1)
#define MXEF_FLAG_EXEC       (1u << 2)
#define MXEF_FLAG_NOBITS     (1u << 3)   /* .bss zero-initialized section */

struct MXEFSection {
    char     name[8];     /* ".text", ".rodata", ".data", ".bss" */
    uint32_t vaddr;       /* virtual address (page-aligned >= 0x00400000) */
    uint32_t file_offset; /* offset inside MXEF file (aligned) */
    uint32_t file_size;   /* bytes stored in file (0 for .bss) */
    uint32_t mem_size;    /* bytes occupied in virtual memory */
    uint32_t flags;       /* MXEF_FLAG_* */
} __attribute__((packed));

struct MXEFHeader {
    uint32_t           magic;
    uint32_t           version;
    uint32_t           entry;
    uint32_t           section_count;
    uint32_t           image_base;
    uint32_t           image_end;   /* page-aligned end of image -> initial heap brk! */
    uint32_t           reserved[2];
    struct MXEFSection sections[MXEF_MAX_SECTIONS];
} __attribute__((packed));

_Static_assert(sizeof(struct MXEFSection) == 28, "MXEFSection size");
_Static_assert(sizeof(struct MXEFHeader) == 32 + 4 * 28, "MXEFHeader size");

#endif
