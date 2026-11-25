#include "header/memory/kheap.h"
#include "header/memory/paging.h"
#include "header/stdlib/string.h"

#define KHEAP_MAGIC      0x4B485031u /* "KHP1" */
#define KHEAP_ALIGN      16u
#define KHEAP_MIN_SPLIT  32u
#define KHEAP_DEFAULT_SLAB_FRAMES 64u /* 256 KiB per expansion slab */

struct KHeapBlock {
    uint32_t           magic;
    uint32_t           size;     /* payload size in bytes */
    uint32_t           is_free;
    struct KHeapBlock *prev;     /* physical neighbor within slab */
    struct KHeapBlock *next;     /* physical neighbor within slab */
    struct KHeapBlock *next_slab;/* only used on slab head */
    uint32_t           slab_frames;
    uint32_t           _pad;
} __attribute__((aligned(16)));

_Static_assert((sizeof(struct KHeapBlock) % KHEAP_ALIGN) == 0, "KHeapBlock alignment");

static struct KHeapBlock *slab_list = NULL;
static struct KHeapStats  heap_stats;
static bool               heap_initialized = false;

static uint32_t kheap_irq_save(void) {
    uint32_t flags;
    __asm__ volatile("pushfl; popl %0; cli" : "=r"(flags) : : "memory");
    return flags;
}

static void kheap_irq_restore(uint32_t flags) {
    __asm__ volatile("pushl %0; popfl" : : "r"(flags) : "memory", "cc");
}

/*
 * kheap_add_slab: Requests contiguous kernel frames from the page allocator
 * (default 256 KiB) and initializes them as a single free `KHeapBlock` slab.
 */
static struct KHeapBlock *kheap_add_slab(uint32_t min_payload) {
    uint32_t needed = min_payload + sizeof(struct KHeapBlock);
    uint32_t frames = (needed + PAGE_FRAME_SIZE - 1u) / PAGE_FRAME_SIZE;
    if (frames < KHEAP_DEFAULT_SLAB_FRAMES)
        frames = KHEAP_DEFAULT_SLAB_FRAMES;

    void *mem = paging_alloc_kernel_frames(frames);
    if (!mem && frames > (needed + PAGE_FRAME_SIZE - 1u) / PAGE_FRAME_SIZE) {
        frames = (needed + PAGE_FRAME_SIZE - 1u) / PAGE_FRAME_SIZE;
        mem = paging_alloc_kernel_frames(frames);
    }
    if (!mem) return NULL;

    uint32_t total = frames * PAGE_FRAME_SIZE;
    struct KHeapBlock *blk = (struct KHeapBlock *)mem;
    blk->magic = KHEAP_MAGIC;
    blk->size = total - sizeof(struct KHeapBlock);
    blk->is_free = 1u;
    blk->prev = NULL;
    blk->next = NULL;
    blk->next_slab = slab_list;
    blk->slab_frames = frames;
    slab_list = blk;

    heap_stats.total_bytes += blk->size;
    heap_stats.free_bytes += blk->size;
    heap_stats.slab_count++;
    return blk;
}

void kheap_init(void) {
    uint32_t flags = kheap_irq_save();
    if (!heap_initialized) {
        slab_list = NULL;
        memset(&heap_stats, 0, sizeof(heap_stats));
        (void)kheap_add_slab(KHEAP_DEFAULT_SLAB_FRAMES * PAGE_FRAME_SIZE - sizeof(struct KHeapBlock));
        heap_initialized = true;
    }
    kheap_irq_restore(flags);
}

/*
 * kmalloc_locked: Best-fit kernel heap allocator (called with IRQs disabled).
 * Aligns `size` to 16 bytes, searches all slabs for the smallest free block
 * that fits, grows a new slab if needed, and splits off excess space if >= 32B.
 */
static void *kmalloc_locked(size_t size) {
    if (!heap_initialized) {
        slab_list = NULL;
        memset(&heap_stats, 0, sizeof(heap_stats));
        heap_initialized = true;
    }
    if (size == 0) size = KHEAP_ALIGN;
    uint32_t aligned = (uint32_t)((size + (KHEAP_ALIGN - 1u)) & ~(KHEAP_ALIGN - 1u));

    /* Best-fit search across all slabs to reduce fragmentation */
    struct KHeapBlock *best = NULL;
    for (struct KHeapBlock *slab = slab_list; slab != NULL; slab = slab->next_slab) {
        for (struct KHeapBlock *cur = slab; cur != NULL; cur = cur->next) {
            if (cur->is_free && cur->size >= aligned) {
                if (!best || cur->size < best->size) {
                    best = cur;
                    if (best->size == aligned) break;
                }
            }
        }
        if (best && best->size == aligned) break;
    }

    if (!best) {
        best = kheap_add_slab(aligned);
        if (!best) return NULL;
    }

    /* Split block if remainder is large enough */
    if (best->size >= aligned + sizeof(struct KHeapBlock) + KHEAP_MIN_SPLIT) {
        struct KHeapBlock *rem = (struct KHeapBlock *)((uint8_t *)(best + 1) + aligned);
        rem->magic = KHEAP_MAGIC;
        rem->size = best->size - aligned - sizeof(struct KHeapBlock);
        rem->is_free = 1u;
        rem->prev = best;
        rem->next = best->next;
        rem->next_slab = NULL;
        rem->slab_frames = 0;
        if (best->next) best->next->prev = rem;
        best->next = rem;
        best->size = aligned;
        heap_stats.total_bytes -= sizeof(struct KHeapBlock);
        heap_stats.free_bytes -= sizeof(struct KHeapBlock);
    }

    best->is_free = 0u;
    heap_stats.used_bytes += best->size;
    if (heap_stats.free_bytes >= best->size) heap_stats.free_bytes -= best->size;
    else heap_stats.free_bytes = 0;
    heap_stats.alloc_count++;
    return (void *)(best + 1);
}

void *kmalloc(size_t size) {
    uint32_t flags = kheap_irq_save();
    void *ptr = kmalloc_locked(size);
    kheap_irq_restore(flags);
    return ptr;
}

void *kzalloc(size_t size) {
    void *ptr = kmalloc(size);
    if (ptr) memset(ptr, 0, size);
    return ptr;
}

/*
 * kfree_locked: Marks a kernel heap block free, coalesces adjacent free `next`
 * and `prev` blocks in the same slab, and reclaims empty expansion slabs back
 * to the page allocator to curb fragmentation and reclaim physical RAM.
 */
static void kfree_locked(void *ptr) {
    if (!ptr) return;
    struct KHeapBlock *blk = ((struct KHeapBlock *)ptr) - 1;
    if (blk->magic != KHEAP_MAGIC || blk->is_free) return;

    blk->is_free = 1u;
    if (heap_stats.used_bytes >= blk->size) heap_stats.used_bytes -= blk->size;
    else heap_stats.used_bytes = 0;
    heap_stats.free_bytes += blk->size;
    heap_stats.free_count++;

    /* Coalesce with next neighbor */
    if (blk->next && blk->next->is_free) {
        struct KHeapBlock *nxt = blk->next;
        blk->size += sizeof(struct KHeapBlock) + nxt->size;
        blk->next = nxt->next;
        if (nxt->next) nxt->next->prev = blk;
        nxt->magic = 0;
        heap_stats.total_bytes += sizeof(struct KHeapBlock);
        heap_stats.free_bytes += sizeof(struct KHeapBlock);
    }

    /* Coalesce with previous neighbor */
    if (blk->prev && blk->prev->is_free) {
        struct KHeapBlock *prv = blk->prev;
        prv->size += sizeof(struct KHeapBlock) + blk->size;
        prv->next = blk->next;
        if (blk->next) blk->next->prev = prv;
        blk->magic = 0;
        heap_stats.total_bytes += sizeof(struct KHeapBlock);
        heap_stats.free_bytes += sizeof(struct KHeapBlock);
        blk = prv;
    }

    if (blk->prev == NULL && blk->next == NULL && blk->slab_frames > 0 && heap_stats.slab_count > 1u) {
        struct KHeapBlock **pp = &slab_list;
        while (*pp && *pp != blk) pp = &(*pp)->next_slab;
        if (*pp == blk) {
            *pp = blk->next_slab;
            if (heap_stats.total_bytes >= blk->size) heap_stats.total_bytes -= blk->size;
            else heap_stats.total_bytes = 0;
            if (heap_stats.free_bytes >= blk->size) heap_stats.free_bytes -= blk->size;
            else heap_stats.free_bytes = 0;
            heap_stats.slab_count--;
            uint32_t frames = blk->slab_frames;
            blk->magic = 0;
            paging_free_kernel_frames(blk, frames);
        }
    }
}

void kfree(void *ptr) {
    uint32_t flags = kheap_irq_save();
    kfree_locked(ptr);
    kheap_irq_restore(flags);
}

/*
 * Resizes an existing kernel heap allocation with IRQs disabled. Handles NULL
 * and zero-size calls like standard `realloc`, keeps the block in place if it
 * already fits `new_size`, or allocates a larger block, copies the old payload,
 * and frees the original block.
 */
void *krealloc(void *ptr, size_t new_size) {
    if (!ptr) return kmalloc(new_size);
    if (new_size == 0) {
        kfree(ptr);
        return NULL;
    }
    uint32_t flags = kheap_irq_save();
    struct KHeapBlock *blk = ((struct KHeapBlock *)ptr) - 1;
    if (blk->magic != KHEAP_MAGIC) {
        kheap_irq_restore(flags);
        return NULL;
    }
    uint32_t old_size = blk->size;
    if (old_size >= new_size) {
        kheap_irq_restore(flags);
        return ptr;
    }
    void *nptr = kmalloc_locked(new_size);
    if (nptr) {
        memcpy(nptr, ptr, old_size);
        kfree_locked(ptr);
    }
    kheap_irq_restore(flags);
    return nptr;
}

void kheap_get_stats(struct KHeapStats *out) {
    if (!out) return;
    uint32_t flags = kheap_irq_save();
    *out = heap_stats;
    kheap_irq_restore(flags);
}
