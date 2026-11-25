#include "user/lib/userlib.h"

/* ============================================================================
 *  1. Dynamic User-Space Heap Allocator (Coalescing Free-List over SYS_SBRK)
 * ============================================================================ */
#define UHEAP_MAGIC     0x55485031u
#define UHEAP_ALIGN     16u
#define UHEAP_MIN_SPLIT 32u
#define UHEAP_CHUNK_MIN 16384u

struct UHeapBlock {
    uint32_t           magic;
    uint32_t           size;
    uint32_t           is_free;
    struct UHeapBlock *next;
} __attribute__((aligned(16)));

static struct UHeapBlock *uheap_head = NULL;

/*
 * uheap_grow: Expands the user-space heap by calling `SYS_SBRK` (rounded up to
 * 4 KiB pages, minimum 16 KiB) and appends the new free block to `uheap_head`.
 */
static struct UHeapBlock *uheap_grow(uint32_t payload_need) {
    uint32_t req = payload_need + sizeof(struct UHeapBlock);
    if (req < UHEAP_CHUNK_MIN) req = UHEAP_CHUNK_MIN;
    req = (req + 4095u) & ~4095u;
    int32_t res = user_syscall(SYS_SBRK, req, 0, 0);
    if (res == -1) return NULL;
    struct UHeapBlock *blk = (struct UHeapBlock *)(uintptr_t)(uint32_t)res;
    blk->magic = UHEAP_MAGIC;
    blk->size = req - sizeof(struct UHeapBlock);
    blk->is_free = 1u;
    blk->next = NULL;

    if (!uheap_head) {
        uheap_head = blk;
        return blk;
    }
    struct UHeapBlock *cur = uheap_head;
    while (cur->next) cur = cur->next;
    uint8_t *cur_end = (uint8_t *)(cur + 1) + cur->size;
    if (cur->is_free && cur_end == (uint8_t *)blk) {
        cur->size += sizeof(struct UHeapBlock) + blk->size;
        return cur;
    }
    cur->next = blk;
    return blk;
}

/*
 * umalloc: User-space first-fit heap allocator over `SYS_SBRK`. Aligns requests
 * to 16 bytes, grows the heap if no free block fits, and splits excess space.
 */
void *umalloc(size_t size) {
    if (size == 0) size = UHEAP_ALIGN;
    uint32_t aligned = (uint32_t)((size + (UHEAP_ALIGN - 1u)) & ~(UHEAP_ALIGN - 1u));
    struct UHeapBlock *cur = uheap_head;
    while (cur) {
        if (cur->is_free && cur->size >= aligned) break;
        cur = cur->next;
    }
    if (!cur) {
        cur = uheap_grow(aligned);
        if (!cur) return NULL;
    }
    if (cur->size >= aligned + sizeof(struct UHeapBlock) + UHEAP_MIN_SPLIT) {
        struct UHeapBlock *rem = (struct UHeapBlock *)((uint8_t *)(cur + 1) + aligned);
        rem->magic = UHEAP_MAGIC;
        rem->size = cur->size - aligned - sizeof(struct UHeapBlock);
        rem->is_free = 1u;
        rem->next = cur->next;
        cur->size = aligned;
        cur->next = rem;
    }
    cur->is_free = 0u;
    return (void *)(cur + 1);
}

void *ucalloc(size_t nmemb, size_t size) {
    size_t total = nmemb * size;
    void *p = umalloc(total);
    if (p) memset(p, 0, total);
    return p;
}

/*
 * Marks a user-space heap block free and walks `uheap_head` to merge any
 * physically adjacent free blocks into larger runs, keeping fragmentation low
 * across repeated shell, pipe, and utility allocations.
 */
void ufree(void *ptr) {
    if (!ptr) return;
    struct UHeapBlock *blk = ((struct UHeapBlock *)ptr) - 1;
    if (blk->magic != UHEAP_MAGIC || blk->is_free) return;
    blk->is_free = 1u;

    /* Coalesce contiguous adjacent free blocks */
    struct UHeapBlock *cur = uheap_head;
    while (cur && cur->next) {
        uint8_t *end = (uint8_t *)(cur + 1) + cur->size;
        if (cur->is_free && cur->next->is_free && end == (uint8_t *)cur->next) {
            cur->size += sizeof(struct UHeapBlock) + cur->next->size;
            cur->next = cur->next->next;
        } else {
            cur = cur->next;
        }
    }
}

void *urealloc(void *ptr, size_t size) {
    if (!ptr) return umalloc(size);
    if (size == 0) { ufree(ptr); return NULL; }
    struct UHeapBlock *blk = ((struct UHeapBlock *)ptr) - 1;
    if (blk->magic != UHEAP_MAGIC) return NULL;
    if (blk->size >= size) return ptr;
    void *nptr = umalloc(size);
    if (!nptr) return NULL;
    memcpy(nptr, ptr, blk->size);
    ufree(ptr);
    return nptr;
}

/* ============================================================================
 *  2. String & Terminal Output Helpers
 * ============================================================================ */
uint32_t u_strlen(const char *s) {
    uint32_t n = 0;
    if (!s) return 0;
    while (s[n]) ++n;
    return n;
}

bool u_streq(const char *a, const char *b) {
    uint32_t na = u_strlen(a);
    return na == u_strlen(b) && memcmp(a, b, na) == 0;
}

bool u_strstarts(const char *s, const char *prefix) {
    uint32_t np = u_strlen(prefix);
    return u_strlen(s) >= np && memcmp(s, prefix, np) == 0;
}

bool u_strends(const char *s, const char *suffix) {
    uint32_t ns = u_strlen(s), nf = u_strlen(suffix);
    return ns >= nf && memcmp(s + ns - nf, suffix, nf) == 0;
}

void u_putc_color(char c, uint8_t color) {
    (void)user_syscall(SYS_PUTCHAR, (uint8_t)c, color, 0);
}

void u_putc(char c) { u_putc_color(c, U_COLOR_WHITE); }

void u_puts_len(const char *s, uint32_t len, uint8_t color) {
    if (s && len) (void)user_syscall(SYS_PUTS, (uintptr_t)s, len, color);
}

void u_puts_color(const char *s, uint8_t color) {
    u_puts_len(s, u_strlen(s), color);
}

void u_puts(const char *s) { u_puts_color(s, U_COLOR_WHITE); }

void u_put_u32(uint32_t val, uint8_t color) {
    char buf[16];
    uint32_t n = 0;
    do { buf[n++] = (char)('0' + (val % 10u)); val /= 10u; } while (val);
    char out[16];
    for (uint32_t i = 0; i < n; ++i) out[i] = buf[n - 1u - i];
    u_puts_len(out, n, color);
}

void u_put_hex(uint32_t val, uint8_t color) {
    static const char hx[] = "0123456789ABCDEF";
    char out[10];
    out[0] = '0'; out[1] = 'x';
    for (int i = 0; i < 8; ++i)
        out[2 + i] = hx[(val >> ((7 - i) * 4)) & 0xFu];
    u_puts_len(out, 10u, color);
}

bool u_parse_u32(const char *s, uint32_t *out) {
    if (!s || !s[0] || !out) return false;
    uint32_t v = 0;
    for (uint32_t i = 0; s[i]; ++i) {
        if (s[i] < '0' || s[i] > '9') return false;
        uint32_t d = (uint32_t)(s[i] - '0');
        if (v > (0xFFFFFFFFu - d) / 10u) return false;
        v = v * 10u + d;
    }
    *out = v;
    return true;
}

bool u_parse_ipv4(const char *s, uint32_t *out_be) {
    if (!s || !out_be) return false;
    uint8_t oct[4] = {0, 0, 0, 0};
    uint32_t part = 0, cur = 0;
    bool has_digit = false;
    for (uint32_t i = 0;; ++i) {
        char c = s[i];
        if (c >= '0' && c <= '9') {
            cur = cur * 10u + (uint32_t)(c - '0');
            if (cur > 255u) return false;
            has_digit = true;
        } else if (c == '.' || c == '\0') {
            if (!has_digit || part >= 4u) return false;
            oct[part++] = (uint8_t)cur;
            cur = 0;
            has_digit = false;
            if (c == '\0') break;
        } else {
            return false;
        }
    }
    if (part != 4u) return false;
    *out_be = ((uint32_t)oct[0]) | ((uint32_t)oct[1] << 8) |
              ((uint32_t)oct[2] << 16) | ((uint32_t)oct[3] << 24);
    return true;
}

void u_put_ipv4(uint32_t ip_be, uint8_t color) {
    u_put_u32(ip_be & 0xFFu, color); u_putc_color('.', color);
    u_put_u32((ip_be >> 8) & 0xFFu, color); u_putc_color('.', color);
    u_put_u32((ip_be >> 16) & 0xFFu, color); u_putc_color('.', color);
    u_put_u32((ip_be >> 24) & 0xFFu, color);
}

/* ============================================================================
 *  3. MariFS User Helpers
 * ============================================================================ */
int32_t u_fs_lookup(uint32_t parent, const char *name, struct MariFSDirItem *item) {
    uint32_t n = u_strlen(name);
    if (!n || n > 255u) return -1;
    struct MariFSRequest r = {
        .buf = NULL, .name = (char *)name, .name_len = (uint8_t)n,
        .parent_inode = parent, .buffer_size = 0, .is_directory = false
    };
    return user_syscall(SYS_LOOKUP, (uintptr_t)&r, (uintptr_t)item, 0);
}

int32_t u_fs_list(uint32_t parent, uint32_t index, struct MariFSDirItem *item) {
    return user_syscall(SYS_LIST, parent, index, (uintptr_t)item);
}

/*
 * u_fs_parent_path: Resolves a relative or absolute path (e.g. "/bin/ls") by
 * walking directory entries from `/` or `cwd` via SYS_LOOKUP, returning the
 * parent directory's inode and the final basename component.
 */
int32_t u_fs_parent_path(uint32_t cwd, const char *path, uint32_t *parent_out, char name_out[256]) {
    uint32_t n = u_strlen(path);
    if (!n || n >= 2048u) return -1;
    uint32_t inode = (path[0] == '/') ? MARIFS_ROOT_ID : cwd;
    uint32_t pos = (path[0] == '/') ? 1u : 0u;
    while (pos < n && path[pos] == '/') ++pos;
    if (pos == n) {
        *parent_out = MARIFS_ROOT_ID;
        name_out[0] = '.'; name_out[1] = '\0';
        return 0;
    }
    for (;;) {
        uint32_t start = pos;
        while (pos < n && path[pos] != '/') ++pos;
        uint32_t bytes = pos - start;
        if (!bytes || bytes > MARIFS_MAX_NAME_LEN) return -1;
        memcpy(name_out, path + start, bytes);
        name_out[bytes] = '\0';
        while (pos < n && path[pos] == '/') ++pos;
        if (pos == n) { *parent_out = inode; return 0; }
        struct MariFSDirItem info;
        if (u_fs_lookup(inode, name_out, &info) != 0 || info.file_type != FS_FT_DIR)
            return -1;
        inode = info.inode;
    }
}

int32_t u_fs_resolve(uint32_t cwd, const char *path, struct MariFSDirItem *item) {
    uint32_t parent = 0;
    char name[256];
    if (u_fs_parent_path(cwd, path, &parent, name) != 0) return -1;
    return u_fs_lookup(parent, name, item);
}

/*
 * Resolves `path` relative to `cwd`, allocates `size + 1` bytes from the user
 * heap, reads the entire regular file via `SYS_FS_READ_OFFSET`, appends a
 * trailing NUL byte for safe text parsing, and returns the buffer to the caller.
 */
uint8_t *u_fs_read_all(uint32_t cwd, const char *path, uint32_t *size_out) {
    struct MariFSDirItem info;
    if (u_fs_resolve(cwd, path, &info) != 0 || info.file_type != FS_FT_REG_FILE)
        return NULL;
    uint8_t *buf = (uint8_t *)umalloc(info.size + 1u);
    if (!buf) return NULL;
    if (info.size > 0) {
        struct UserFSReadOffsetReq req = { .offset = 0, .buf = buf, .length = info.size };
        int32_t got = user_syscall(SYS_FS_READ_OFFSET, info.inode, (uintptr_t)&req, 0);
        if (got != (int32_t)info.size) { ufree(buf); return NULL; }
    }
    buf[info.size] = '\0';
    if (size_out) *size_out = info.size;
    return buf;
}

int32_t u_fs_write_file(uint32_t parent, const char *name, const void *data, uint32_t size, bool replace) {
    uint32_t n = u_strlen(name);
    if (!n || n > MARIFS_MAX_NAME_LEN) return -1;
    struct MariFSRequest r = {
        .buf = (void *)data, .name = (char *)name, .name_len = (uint8_t)n,
        .parent_inode = parent, .buffer_size = size, .is_directory = false
    };
    if (replace) {
        struct MariFSDirItem existing;
        if (u_fs_lookup(parent, name, &existing) == 0 && existing.file_type == FS_FT_REG_FILE)
            (void)user_syscall(SYS_DELETE, (uintptr_t)&r, 0, 0);
    }
    return user_syscall(SYS_WRITE, (uintptr_t)&r, 0, 0);
}

/*
 * Drains all piped standard input available to the current process via repeated
 * `SYS_READ_STDIN` calls, doubling the heap buffer as needed and NUL-terminating
 * the result so commands like `grep` and `cat` can consume arbitrary pipe sizes.
 */
uint8_t *u_read_all_stdin(uint32_t *size_out) {
    uint32_t cap = 4096u, len = 0;
    uint8_t *buf = (uint8_t *)umalloc(cap);
    if (!buf) return NULL;
    for (;;) {
        if (len + 1024u > cap) {
            cap *= 2u;
            uint8_t *nb = (uint8_t *)urealloc(buf, cap);
            if (!nb) { ufree(buf); return NULL; }
            buf = nb;
        }
        int32_t got = user_syscall(SYS_READ_STDIN, (uintptr_t)(buf + len), cap - len - 1u, 0);
        if (got <= 0) break;
        len += (uint32_t)got;
    }
    buf[len] = '\0';
    if (size_out) *size_out = len;
    return buf;
}
