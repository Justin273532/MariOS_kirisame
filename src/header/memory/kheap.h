#ifndef _KHEAP_H
#define _KHEAP_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

struct KHeapStats {
    uint32_t total_bytes;
    uint32_t used_bytes;
    uint32_t free_bytes;
    uint32_t alloc_count;
    uint32_t free_count;
    uint32_t slab_count;
};

void  kheap_init(void);
void *kmalloc(size_t size);
void *kzalloc(size_t size);
void *krealloc(void *ptr, size_t new_size);
void  kfree(void *ptr);
void  kheap_get_stats(struct KHeapStats *out);

#endif
