#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <errno.h>
#include <unistd.h>
#include <sys/stat.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdbool.h>
#include "header/user/syscall.h"

int errno = 0;

/* ============================================================================
 *  1. Heap Allocator (12 MiB Demand-Zero BSS with Free-List Coalescing)
 * ============================================================================ */
#define DOOM_HEAP_SIZE (12u * 1024u * 1024u)

struct HeapBlock {
    uint32_t size;
    uint32_t is_free;
    struct HeapBlock *next;
    uint32_t _pad;
};

static uint8_t doom_heap[DOOM_HEAP_SIZE] __attribute__((aligned(16)));
static struct HeapBlock *heap_head = NULL;

static void heap_init(void) {
    if (heap_head) return;
    heap_head = (struct HeapBlock *)doom_heap;
    heap_head->size = DOOM_HEAP_SIZE - sizeof(struct HeapBlock);
    heap_head->is_free = 1;
    heap_head->next = NULL;
}

/*
 * First-fit heap allocator backing DOOM's zone memory inside a 12 MiB demand-zero
 * BSS pool. Aligns requests to 16 bytes, walks `heap_head` for the first free
 * block that fits, splits excess space when >= 32 B remain, and returns a pointer
 * right past the `HeapBlock` header.
 */
void *malloc(size_t size) {
    if (size == 0) size = 1;
    size = (size + 15u) & ~15u;
    heap_init();

    struct HeapBlock *cur = heap_head;
    while (cur) {
        if (cur->is_free && cur->size >= size) {
            if (cur->size >= size + sizeof(struct HeapBlock) + 32u) {
                struct HeapBlock *split = (struct HeapBlock *)((uint8_t *)(cur + 1) + size);
                split->size = cur->size - (uint32_t)size - sizeof(struct HeapBlock);
                split->is_free = 1;
                split->next = cur->next;
                cur->size = (uint32_t)size;
                cur->next = split;
            }
            cur->is_free = 0;
            return (void *)(cur + 1);
        }
        cur = cur->next;
    }
    return NULL;
}

void *calloc(size_t nmemb, size_t size) {
    size_t total = nmemb * size;
    void *p = malloc(total);
    if (p) memset(p, 0, total);
    return p;
}

void free(void *ptr) {
    if (!ptr) return;
    struct HeapBlock *blk = ((struct HeapBlock *)ptr) - 1;
    blk->is_free = 1;
    /* Coalesce adjacent free blocks */
    struct HeapBlock *cur = heap_head;
    while (cur && cur->next) {
        if (cur->is_free && cur->next->is_free) {
            cur->size += sizeof(struct HeapBlock) + cur->next->size;
            cur->next = cur->next->next;
        } else {
            cur = cur->next;
        }
    }
}

void *realloc(void *ptr, size_t size) {
    if (!ptr) return malloc(size);
    if (size == 0) { free(ptr); return NULL; }
    struct HeapBlock *blk = ((struct HeapBlock *)ptr) - 1;
    if (blk->size >= size) return ptr;
    void *nptr = malloc(size);
    if (!nptr) return NULL;
    memcpy(nptr, ptr, blk->size);
    free(ptr);
    return nptr;
}

/* ============================================================================
 *  2. Virtualized WAD (64 KiB Cache) + Persistent MariFS (/doom/*) FILE* I/O
 * ============================================================================ */
#define WAD_CACHE_SIZE   65536u
#define MAX_OPEN_FILES   16
#define DOOM_MAX_FWRITE  (1024u * 1024u)

struct _DOOM_FILE {
    bool used;
    bool is_wad;
    bool is_writable;
    bool dirty;
    char name[56];
    uint8_t *buf;
    uint32_t cap;
    uint32_t pos;
    uint32_t length;
    bool eof_flag;
};

static struct _DOOM_FILE file_pool[MAX_OPEN_FILES];
static struct _DOOM_FILE std_in_file, std_out_file, std_err_file;
FILE *stdin = &std_in_file;
FILE *stdout = &std_out_file;
FILE *stderr = &std_err_file;

static uint8_t wad_cache[WAD_CACHE_SIZE];
static uint32_t wad_cache_start = 0xFFFFFFFFu;
static uint32_t wad_cache_len = 0;
static uint32_t doom_save_dir_inode = 0;

static bool path_is_wad(const char *path) {
    if (!path) return false;
    const char *base = path;
    for (const char *p = path; *p; ++p)
        if (*p == '/' || *p == '\\') base = p + 1;
    return strcasecmp(base, "doom1.wad") == 0 ||
           strcasecmp(base, "doom.wad") == 0 ||
           strcasecmp(base, "doom2.wad") == 0;
}

static uint32_t wad_total_size(void) {
    int32_t sz = user_syscall(SYS_WAD_INFO, 0, 0, 0);
    return sz > 0 ? (uint32_t)sz : 0u;
}

static bool extract_basename(const char *path, char out[56]) {
    if (!path || !*path) return false;
    const char *base = path;
    for (const char *p = path; *p; ++p)
        if (*p == '/' || *p == '\\') base = p + 1;
    if (!*base || strcmp(base, ".") == 0 || strcmp(base, "..") == 0)
        return false;
    size_t n = strlen(base);
    if (n > 55u) n = 55u;
    memcpy(out, base, n);
    out[n] = '\0';
    return true;
}

static uint32_t doom_ensure_save_dir(void) {
    if (doom_save_dir_inode != 0) return doom_save_dir_inode;
    char dname[5] = "doom";
    struct MariFSRequest req = {
        .buf = NULL, .name = dname, .name_len = 4,
        .parent_inode = MARIFS_ROOT_ID, .buffer_size = 0, .is_directory = true
    };
    struct MariFSDirItem item;
    memset(&item, 0, sizeof(item));
    if (user_syscall(SYS_LOOKUP, (uintptr_t)&req, (uintptr_t)&item, 0) == 0 &&
        item.file_type == FS_FT_DIR) {
        doom_save_dir_inode = item.inode;
        return doom_save_dir_inode;
    }
    int8_t rc = -1;
    (void)user_syscall(SYS_WRITE, (uintptr_t)&req, (uintptr_t)&rc, 0);
    memset(&item, 0, sizeof(item));
    if (user_syscall(SYS_LOOKUP, (uintptr_t)&req, (uintptr_t)&item, 0) == 0 &&
        item.file_type == FS_FT_DIR) {
        doom_save_dir_inode = item.inode;
        return doom_save_dir_inode;
    }
    return MARIFS_ROOT_ID;
}

static bool marifs_lookup_in_doom(const char *base, struct MariFSDirItem *out_item) {
    uint32_t dir = doom_ensure_save_dir();
    char nb[56];
    size_t nlen = strlen(base);
    if (nlen == 0 || nlen > 55u) return false;
    memcpy(nb, base, nlen + 1u);
    struct MariFSRequest req = {
        .buf = NULL, .name = nb, .name_len = (uint8_t)nlen,
        .parent_inode = dir, .buffer_size = 0, .is_directory = false
    };
    memset(out_item, 0, sizeof(*out_item));
    return user_syscall(SYS_LOOKUP, (uintptr_t)&req, (uintptr_t)out_item, 0) == 0 &&
           out_item->file_type == FS_FT_REG_FILE;
}

static bool marifs_delete_in_doom(const char *base) {
    uint32_t dir = doom_ensure_save_dir();
    char nb[56];
    size_t nlen = strlen(base);
    if (nlen == 0 || nlen > 55u) return false;
    memcpy(nb, base, nlen + 1u);
    struct MariFSRequest req = {
        .buf = NULL, .name = nb, .name_len = (uint8_t)nlen,
        .parent_inode = dir, .buffer_size = 0, .is_directory = false
    };
    int8_t rc = -1;
    (void)user_syscall(SYS_DELETE, (uintptr_t)&req, (uintptr_t)&rc, 0);
    return rc == 0;
}

static bool marifs_read_whole_file(uint32_t inode, uint8_t *dst, uint32_t len) {
    if (len == 0) return true;
    /* Pre-touch every page in Ring 3 so zero demand-fault occurs inside kernel ATA CLI */
    memset(dst, 0, len);
    uint32_t off = 0;
    while (off < len) {
        uint32_t chunk = len - off;
        if (chunk > 32768u) chunk = 32768u;
        struct UserFSReadOffsetReq rreq = { .offset = off, .buf = dst + off, .length = chunk };
        int32_t got = user_syscall(SYS_FS_READ_OFFSET, inode, (uintptr_t)&rreq, 0);
        if (got <= 0) return false;
        off += (uint32_t)got;
    }
    return true;
}

/*
 * Opens a virtualized `FILE*` stream for DOOM. Read-only opens of `doom1.wad`
 * bind directly to the kernel's `SYS_WAD_READ` streaming interface; all other
 * files (configs and savegames) map to persistent files under `/doom/` in MariFS,
 * buffered in RAM until `fclose()`.
 */
FILE *fopen(const char *path, const char *mode) {
    if (!path || !mode) return NULL;
    bool want_write = (strchr(mode, 'w') != NULL);
    bool want_append = (strchr(mode, 'a') != NULL);
    bool want_plus = (strchr(mode, '+') != NULL);

    /* Fast path: read-only WAD backed by 64 KiB read-ahead cache */
    if (!want_write && !want_append && path_is_wad(path)) {
        uint32_t len = wad_total_size();
        if (len == 0) return NULL;
        for (int i = 0; i < MAX_OPEN_FILES; ++i) {
            if (!file_pool[i].used) {
                memset(&file_pool[i], 0, sizeof(file_pool[i]));
                file_pool[i].used = true;
                file_pool[i].is_wad = true;
                file_pool[i].length = len;
                return &file_pool[i];
            }
        }
        return NULL;
    }

    char base[56];
    if (!extract_basename(path, base)) return NULL;

    int slot = -1;
    for (int i = 0; i < MAX_OPEN_FILES; ++i) {
        if (!file_pool[i].used) { slot = i; break; }
    }
    if (slot < 0) return NULL;

    struct _DOOM_FILE *fp = &file_pool[slot];
    memset(fp, 0, sizeof(*fp));
    strcpy(fp->name, base);

    if (want_write || want_append) {
        uint32_t init_cap = 32768u;
        uint32_t existing_len = 0;
        struct MariFSDirItem item;
        if (want_append && marifs_lookup_in_doom(base, &item)) {
            if (item.size > DOOM_MAX_FWRITE) return NULL;
            existing_len = item.size;
            while (init_cap < existing_len + 4096u && init_cap < DOOM_MAX_FWRITE)
                init_cap *= 2u;
            if (init_cap < existing_len) init_cap = DOOM_MAX_FWRITE;
        }
        uint8_t *buf = (uint8_t *)malloc(init_cap);
        if (!buf) return NULL;
        if (want_append && existing_len > 0) {
            if (!marifs_read_whole_file(item.inode, buf, existing_len)) {
                free(buf);
                return NULL;
            }
        }
        fp->used = true;
        fp->is_writable = true;
        fp->dirty = true;
        fp->buf = buf;
        fp->cap = init_cap;
        fp->length = existing_len;
        fp->pos = want_append ? existing_len : 0u;
        return fp;
    }

    /* Read mode on persistent MariFS file in /doom/ */
    struct MariFSDirItem item;
    if (!marifs_lookup_in_doom(base, &item)) return NULL;
    uint32_t alloc_sz = item.size > 0 ? item.size : 1u;
    uint8_t *buf = (uint8_t *)malloc(alloc_sz);
    if (!buf) return NULL;
    if (item.size > 0 && !marifs_read_whole_file(item.inode, buf, item.size)) {
        free(buf);
        return NULL;
    }
    fp->used = true;
    fp->is_writable = want_plus;
    fp->buf = buf;
    fp->cap = alloc_sz;
    fp->length = item.size;
    fp->pos = 0;
    return fp;
}

/*
 * Closes a DOOM `FILE*` handle. If opened for writing and modified (`dirty`),
 * replaces the corresponding file inside MariFS `/doom/` via `SYS_DELETE` +
 * `SYS_WRITE` so settings (`default.cfg`) and savegames persist across reboots,
 * then frees its staging buffer and clears the pool slot.
 */
int fclose(FILE *fp) {
    if (!fp || fp == stdin || fp == stdout || fp == stderr) return 0;
    if (!fp->used) return 0;
    int ret = 0;
    if (fp->is_writable && fp->dirty && fp->name[0]) {
        uint32_t dir = doom_ensure_save_dir();
        (void)marifs_delete_in_doom(fp->name);
        static uint8_t empty_dummy = 0;
        void *wbuf = (fp->length > 0 && fp->buf) ? (void *)fp->buf : (void *)&empty_dummy;
        struct MariFSRequest req = {
            .buf = wbuf,
            .name = fp->name,
            .name_len = (uint8_t)strlen(fp->name),
            .parent_inode = dir,
            .buffer_size = fp->length,
            .is_directory = false
        };
        int8_t rc = -1;
        (void)user_syscall(SYS_WRITE, (uintptr_t)&req, (uintptr_t)&rc, 0);
        if (rc != 0) ret = EOF;
    }
    if (fp->buf) free(fp->buf);
    memset(fp, 0, sizeof(*fp));
    return ret;
}

int fseek(FILE *fp, long offset, int whence) {
    if (!fp || !fp->used) return -1;
    int64_t next = fp->pos;
    if (whence == SEEK_SET) next = offset;
    else if (whence == SEEK_CUR) next = (int64_t)fp->pos + offset;
    else if (whence == SEEK_END) next = (int64_t)fp->length + offset;
    else return -1;
    if (next < 0) next = 0;
    if (next > (int64_t)fp->length) next = fp->length;
    fp->pos = (uint32_t)next;
    fp->eof_flag = false;
    return 0;
}

long ftell(FILE *fp) {
    if (!fp || !fp->used) return -1;
    return (long)fp->pos;
}

int feof(FILE *fp) { return (!fp || fp->eof_flag) ? 1 : 0; }
int ferror(FILE *fp) { (void)fp; return 0; }
int fflush(FILE *fp) { (void)fp; return 0; }

/*
 * Reads `nmemb` items of `size` bytes from a DOOM stream. Regular `/doom/` files
 * copy directly from memory; WAD reads check a 64 KiB aligned read-ahead cache
 * first (bypassing cache on large reads >= 64 KiB) to avoid excessive ATA I/O
 * during level and texture loading.
 */
size_t fread(void *ptr, size_t size, size_t nmemb, FILE *fp) {
    if (!ptr || !fp || !fp->used || size == 0 || nmemb == 0) return 0;
    size_t want = size * nmemb;
    if (fp->pos >= fp->length) { fp->eof_flag = true; return 0; }
    if (want > fp->length - fp->pos) want = fp->length - fp->pos;

    if (!fp->is_wad) {
        if (!fp->buf) return 0;
        memcpy(ptr, fp->buf + fp->pos, want);
        fp->pos += (uint32_t)want;
        if (want < size * nmemb) fp->eof_flag = true;
        return want / size;
    }

    uint8_t *dst = (uint8_t *)ptr;
    size_t done = 0;
    while (done < want) {
        uint32_t cur = fp->pos + (uint32_t)done;
        if (wad_cache_len > 0 && cur >= wad_cache_start && cur < wad_cache_start + wad_cache_len) {
            uint32_t avail = (wad_cache_start + wad_cache_len) - cur;
            uint32_t take = (want - done < avail) ? (uint32_t)(want - done) : avail;
            memcpy(dst + done, wad_cache + (cur - wad_cache_start), take);
            done += take;
            continue;
        }
        /* Large reads bypass cache directly for speed; small reads refill 64 KiB cache */
        if (want - done >= WAD_CACHE_SIZE) {
            int32_t got = user_syscall(SYS_WAD_READ, cur, (uintptr_t)(dst + done), (uint32_t)(want - done));
            if (got <= 0) break;
            done += (size_t)got;
        } else {
            uint32_t aligned = cur & ~511u;
            uint32_t req = WAD_CACHE_SIZE;
            if (req > fp->length - aligned) req = fp->length - aligned;
            int32_t got = user_syscall(SYS_WAD_READ, aligned, (uintptr_t)wad_cache, req);
            if (got <= 0) break;
            wad_cache_start = aligned;
            wad_cache_len = (uint32_t)got;
        }
    }

    fp->pos += (uint32_t)done;
    if (done < size * nmemb) fp->eof_flag = true;
    return done / size;
}

/*
 * Writes `nmemb` items of `size` bytes into a writable `/doom/` file's in-memory
 * buffer, growing capacity geometrically up to `DOOM_MAX_FWRITE` (1 MiB) and
 * marking the stream dirty for persistence on `fclose()`. Silently absorbs
 * stdout/stderr writes while fullscreen graphics is active.
 */
size_t fwrite(const void *ptr, size_t size, size_t nmemb, FILE *fp) {
    if (!ptr || size == 0 || nmemb == 0) return 0;
    if (fp == stdout || fp == stderr) return nmemb;
    if (!fp || !fp->used || !fp->is_writable) return 0;
    size_t want = size * nmemb;
    uint32_t end_pos = fp->pos + (uint32_t)want;
    if (end_pos > DOOM_MAX_FWRITE) return 0;
    if (end_pos > fp->cap) {
        uint32_t new_cap = fp->cap ? fp->cap : 32768u;
        while (new_cap < end_pos) {
            new_cap *= 2u;
            if (new_cap > DOOM_MAX_FWRITE) { new_cap = DOOM_MAX_FWRITE; break; }
        }
        uint8_t *nbuf = (uint8_t *)realloc(fp->buf, new_cap);
        if (!nbuf) return 0;
        fp->buf = nbuf;
        fp->cap = new_cap;
    }
    memcpy(fp->buf + fp->pos, ptr, want);
    fp->pos = end_pos;
    if (fp->pos > fp->length) fp->length = fp->pos;
    fp->dirty = true;
    return nmemb;
}

int fgetc(FILE *fp) {
    unsigned char ch;
    return fread(&ch, 1, 1, fp) == 1 ? (int)ch : EOF;
}

char *fgets(char *s, int size, FILE *fp) {
    if (!s || size <= 0) return NULL;
    int i = 0;
    while (i + 1 < size) {
        int c = fgetc(fp);
        if (c == EOF) break;
        s[i++] = (char)c;
        if (c == '\n') break;
    }
    if (i == 0) return NULL;
    s[i] = '\0';
    return s;
}

int remove(const char *path) {
    char base[56];
    if (!extract_basename(path, base)) return -1;
    return marifs_delete_in_doom(base) ? 0 : -1;
}

int rename(const char *a, const char *b) {
    char src_base[56], dst_base[56];
    if (!extract_basename(a, src_base) || !extract_basename(b, dst_base)) return -1;
    if (strcmp(src_base, dst_base) == 0) return 0;
    uint32_t dir = doom_ensure_save_dir();
    (void)marifs_delete_in_doom(dst_base);
    struct MariFSRequest sreq = {
        .buf = NULL, .name = src_base, .name_len = (uint8_t)strlen(src_base),
        .parent_inode = dir, .buffer_size = 0, .is_directory = false
    };
    struct MariFSRequest dreq = {
        .buf = NULL, .name = dst_base, .name_len = (uint8_t)strlen(dst_base),
        .parent_inode = dir, .buffer_size = 0, .is_directory = false
    };
    return user_syscall(SYS_MOVE, (uintptr_t)&sreq, (uintptr_t)&dreq, 0) == 0 ? 0 : -1;
}

int mkdir(const char *path, mode_t mode) {
    (void)path; (void)mode;
    (void)doom_ensure_save_dir();
    return 0;
}

int isatty(int fd) { (void)fd; return 0; }

int access(const char *pathname, int mode) {
    (void)mode;
    if (path_is_wad(pathname) && wad_total_size() > 0) return 0;
    char base[56];
    struct MariFSDirItem item;
    if (extract_basename(pathname, base) && marifs_lookup_in_doom(base, &item))
        return 0;
    return -1;
}

int stat(const char *path, struct stat *buf) {
    if (!path || !buf) return -1;
    if (path_is_wad(path)) {
        uint32_t sz = wad_total_size();
        if (!sz) return -1;
        buf->st_mode = S_IFREG;
        buf->st_size = sz;
        return 0;
    }
    char base[56];
    struct MariFSDirItem item;
    if (extract_basename(path, base) && marifs_lookup_in_doom(base, &item)) {
        buf->st_mode = S_IFREG;
        buf->st_size = item.size;
        return 0;
    }
    return -1;
}

/* ============================================================================
 *  3. String, Sorting, Conversion & Formatting Functions
 * ============================================================================ */
size_t strlen(const char *s) { size_t n = 0; while (s[n]) ++n; return n; }

char *strcpy(char *dest, const char *src) {
    char *r = dest;
    while ((*dest++ = *src++)) {}
    return r;
}

char *strncpy(char *dest, const char *src, size_t n) {
    size_t i = 0;
    for (; i < n && src[i]; ++i) dest[i] = src[i];
    for (; i < n; ++i) dest[i] = '\0';
    return dest;
}

char *strcat(char *dest, const char *src) {
    char *p = dest + strlen(dest);
    while ((*p++ = *src++)) {}
    return dest;
}

char *strncat(char *dest, const char *src, size_t n) {
    char *p = dest + strlen(dest);
    size_t i = 0;
    for (; i < n && src[i]; ++i) p[i] = src[i];
    p[i] = '\0';
    return dest;
}

int strcmp(const char *s1, const char *s2) {
    while (*s1 && (*s1 == *s2)) { ++s1; ++s2; }
    return (unsigned char)*s1 - (unsigned char)*s2;
}

int strncmp(const char *s1, const char *s2, size_t n) {
    for (size_t i = 0; i < n; ++i) {
        if (s1[i] != s2[i] || !s1[i])
            return (unsigned char)s1[i] - (unsigned char)s2[i];
    }
    return 0;
}

int strcasecmp(const char *s1, const char *s2) {
    while (*s1 && tolower((unsigned char)*s1) == tolower((unsigned char)*s2)) { ++s1; ++s2; }
    return tolower((unsigned char)*s1) - tolower((unsigned char)*s2);
}

int strncasecmp(const char *s1, const char *s2, size_t n) {
    for (size_t i = 0; i < n; ++i) {
        int a = tolower((unsigned char)s1[i]);
        int b = tolower((unsigned char)s2[i]);
        if (a != b || !s1[i]) return a - b;
    }
    return 0;
}

char *strchr(const char *s, int c) {
    for (; *s; ++s) if ((unsigned char)*s == (unsigned char)c) return (char *)s;
    return c == 0 ? (char *)s : NULL;
}

char *strrchr(const char *s, int c) {
    const char *last = NULL;
    for (; *s; ++s) if ((unsigned char)*s == (unsigned char)c) last = s;
    return c == 0 ? (char *)s : (char *)last;
}

char *strstr(const char *haystack, const char *needle) {
    if (!*needle) return (char *)haystack;
    size_t nlen = strlen(needle);
    for (; *haystack; ++haystack)
        if (*haystack == *needle && strncmp(haystack, needle, nlen) == 0)
            return (char *)haystack;
    return NULL;
}

void *memchr(const void *s, int c, size_t n) {
    const unsigned char *p = s;
    for (size_t i = 0; i < n; ++i)
        if (p[i] == (unsigned char)c) return (void *)(p + i);
    return NULL;
}

char *strdup(const char *s) {
    size_t n = strlen(s) + 1;
    char *p = malloc(n);
    if (p) memcpy(p, s, n);
    return p;
}

char *strerror(int errnum) { (void)errnum; return "error"; }

int abs(int j) { return j < 0 ? -j : j; }
long labs(long j) { return j < 0 ? -j : j; }

long strtol(const char *nptr, char **endptr, int base) {
    const char *s = nptr;
    while (isspace((unsigned char)*s)) ++s;
    bool neg = false;
    if (*s == '-') { neg = true; ++s; }
    else if (*s == '+') ++s;
    if (base == 0) {
        if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) { base = 16; s += 2; }
        else if (s[0] == '0') { base = 8; ++s; }
        else base = 10;
    } else if (base == 16 && s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
        s += 2;
    }
    unsigned long val = 0;
    while (*s) {
        int d;
        if (*s >= '0' && *s <= '9') d = *s - '0';
        else if (*s >= 'a' && *s <= 'z') d = *s - 'a' + 10;
        else if (*s >= 'A' && *s <= 'Z') d = *s - 'A' + 10;
        else break;
        if (d >= base) break;
        val = val * (unsigned long)base + (unsigned long)d;
        ++s;
    }
    if (endptr) *endptr = (char *)s;
    return neg ? -(long)val : (long)val;
}

unsigned long strtoul(const char *nptr, char **endptr, int base) {
    return (unsigned long)strtol(nptr, endptr, base);
}

int atoi(const char *nptr) { return (int)strtol(nptr, NULL, 10); }
long atol(const char *nptr) { return strtol(nptr, NULL, 10); }
double atof(const char *nptr) { return (double)strtol(nptr, NULL, 10); }

static unsigned int rand_seed = 1;
void srand(unsigned int seed) { rand_seed = seed; }
int rand(void) { rand_seed = rand_seed * 1103515245u + 12345u; return (int)((rand_seed >> 16) & 0x7FFFu); }

void qsort(void *base, size_t nmemb, size_t size, int (*compar)(const void *, const void *)) {
    uint8_t *arr = (uint8_t *)base;
    uint8_t tmp[64];
    for (size_t i = 1; i < nmemb; ++i) {
        size_t j = i;
        while (j > 0 && compar(arr + (j - 1) * size, arr + j * size) > 0) {
            uint8_t *a = arr + (j - 1) * size;
            uint8_t *b = arr + j * size;
            size_t off = 0;
            while (off < size) {
                size_t chunk = (size - off > sizeof(tmp)) ? sizeof(tmp) : (size - off);
                memcpy(tmp, a + off, chunk);
                memcpy(a + off, b + off, chunk);
                memcpy(b + off, tmp, chunk);
                off += chunk;
            }
            --j;
        }
    }
}

char *getenv(const char *name) { (void)name; return NULL; }
int system(const char *command) { (void)command; return -1; }

void exit(int status) {
    (void)user_syscall(SYS_GFX_EXIT, 0, 0, 0);
    (void)user_syscall(SYS_EXIT, (uintptr_t)status, 0, 0);
    for (;;) {}
}

void abort(void) { exit(1); }

/* Minimal vsnprintf for DOOM HUD strings, lump names & formatting */
static void out_ch(char *buf, size_t size, size_t *pos, char c) {
    if (*pos + 1 < size) buf[*pos] = c;
    ++(*pos);
}

/*
 * Minimal freestanding `vsnprintf` implementation supporting DOOM's HUD, lump
 * names, and config serialization (`%s`, `%c`, `%d/%i/%u/%x/%X/%p`, width,
 * precision, `-` left-align, and `0` zero-padding), always NUL-terminating `str`
 * within `size` and returning the full untruncated character count.
 */
int vsnprintf(char *str, size_t size, const char *fmt, va_list ap) {
    size_t pos = 0;
    if (!str) size = 0;
    for (const char *p = fmt; *p; ++p) {
        if (*p != '%') { out_ch(str, size, &pos, *p); continue; }
        ++p;
        bool left = false, zero = false;
        while (*p == '-' || *p == '0' || *p == '+' || *p == ' ') {
            if (*p == '-') left = true;
            if (*p == '0') zero = true;
            ++p;
        }
        int width = 0;
        while (*p >= '0' && *p <= '9') { width = width * 10 + (*p - '0'); ++p; }
        int prec = -1;
        if (*p == '.') {
            ++p; prec = 0;
            while (*p >= '0' && *p <= '9') { prec = prec * 10 + (*p - '0'); ++p; }
        }
        while (*p == 'l' || *p == 'h' || *p == 'z') ++p;
        char spec = *p;
        if (!spec) break;

        if (spec == '%') {
            out_ch(str, size, &pos, '%');
        } else if (spec == 'c') {
            out_ch(str, size, &pos, (char)va_arg(ap, int));
        } else if (spec == 's') {
            const char *s = va_arg(ap, const char *);
            if (!s) s = "(null)";
            int len = (int)strlen(s);
            if (prec >= 0 && prec < len) len = prec;
            int pad = width > len ? width - len : 0;
            if (!left) while (pad--) out_ch(str, size, &pos, ' ');
            for (int i = 0; i < len; ++i) out_ch(str, size, &pos, s[i]);
            if (left) while (pad--) out_ch(str, size, &pos, ' ');
        } else if (spec == 'd' || spec == 'i' || spec == 'u' || spec == 'x' || spec == 'X' || spec == 'p') {
            uint32_t uval;
            bool neg = false;
            if (spec == 'd' || spec == 'i') {
                int32_t v = va_arg(ap, int32_t);
                if (v < 0) { neg = true; uval = (uint32_t)(-(int64_t)v); }
                else uval = (uint32_t)v;
            } else {
                uval = va_arg(ap, uint32_t);
            }
            uint32_t base = (spec == 'x' || spec == 'X' || spec == 'p') ? 16u : 10u;
            const char *digits = (spec == 'X') ? "0123456789ABCDEF" : "0123456789abcdef";
            char tmp[24];
            int n = 0;
            do { tmp[n++] = digits[uval % base]; uval /= base; } while (uval);
            int prec_zeros = (prec > n) ? (prec - n) : 0;
            int total = n + prec_zeros + (neg ? 1 : 0);
            int pad = width > total ? width - total : 0;
            if (!left && (!zero || prec >= 0)) while (pad--) out_ch(str, size, &pos, ' ');
            if (neg) out_ch(str, size, &pos, '-');
            if (!left && zero && prec < 0) while (pad--) out_ch(str, size, &pos, '0');
            while (prec_zeros--) out_ch(str, size, &pos, '0');
            while (n--) out_ch(str, size, &pos, tmp[n]);
            if (left) while (pad--) out_ch(str, size, &pos, ' ');
        }
    }
    if (size > 0) str[pos < size ? pos : size - 1] = '\0';
    return (int)pos;
}

int snprintf(char *str, size_t size, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    int r = vsnprintf(str, size, fmt, ap);
    va_end(ap);
    return r;
}

int sprintf(char *str, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    int r = vsnprintf(str, 4096, fmt, ap);
    va_end(ap);
    return r;
}

/* Keep DOOM's stdout/stderr silent while VGA Mode 13h is active,
 * but allow fprintf/fputs to write to real MariFS files (e.g. default.cfg). */
int vfprintf(FILE *fp, const char *fmt, va_list ap) {
    if (!fp || fp == stdout || fp == stderr || !fp->used || !fp->is_writable) return 0;
    char tmp[512];
    int n = vsnprintf(tmp, sizeof(tmp), fmt, ap);
    if (n <= 0) return 0;
    size_t w = (size_t)n < sizeof(tmp) ? (size_t)n : (sizeof(tmp) - 1u);
    return (int)fwrite(tmp, 1, w, fp);
}
int vprintf(const char *fmt, va_list ap) { (void)fmt; (void)ap; return 0; }
int fprintf(FILE *fp, const char *fmt, ...) {
    if (!fp || fp == stdout || fp == stderr || !fp->used || !fp->is_writable) return 0;
    va_list ap;
    va_start(ap, fmt);
    int r = vfprintf(fp, fmt, ap);
    va_end(ap);
    return r;
}
int printf(const char *fmt, ...) { (void)fmt; return 0; }
int puts(const char *s) { (void)s; return 0; }
int fputs(const char *s, FILE *fp) {
    if (!s || !fp || fp == stdout || fp == stderr || !fp->used || !fp->is_writable) return 0;
    size_t n = strlen(s);
    return fwrite(s, 1, n, fp) == n ? (int)n : EOF;
}
int putchar(int c) { return c; }

int sscanf(const char *str, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    int matched = 0;
    const char *s = str;
    for (const char *f = fmt; *f && *s; ++f) {
        if (isspace((unsigned char)*f)) {
            while (isspace((unsigned char)*s)) ++s;
            continue;
        }
        if (*f != '%') {
            if (*s != *f) break;
            ++s;
            continue;
        }
        ++f;
        while (*f == 'l' || *f == 'h') ++f;
        if (*f == 'd' || *f == 'i' || *f == 'x' || *f == 'u') {
            char *end = NULL;
            int base = (*f == 'x') ? 16 : (*f == 'i' ? 0 : 10);
            long v = strtol(s, &end, base);
            if (end == s) break;
            *va_arg(ap, int *) = (int)v;
            s = end;
            ++matched;
        } else if (*f == 's') {
            while (isspace((unsigned char)*s)) ++s;
            char *dst = va_arg(ap, char *);
            int n = 0;
            while (*s && !isspace((unsigned char)*s)) { dst[n++] = *s++; }
            dst[n] = '\0';
            if (n == 0) break;
            ++matched;
        } else {
            break;
        }
    }
    va_end(ap);
    return matched;
}

/* ============================================================================
 *  4. Freestanding 64-bit Integer Division Helpers (for i386 -ffreestanding)
 * ============================================================================ */
/*
 * Software 64-bit unsigned integer division and remainder (`num / den`) for
 * freestanding i386 builds where libgcc's 64-bit runtime helpers are omitted.
 * Performs bitwise restoring long division across all 64 bits and optionally
 * writes the remainder to `*rem_out`.
 */
uint64_t __udivmoddi4(uint64_t num, uint64_t den, uint64_t *rem_out) {
    uint64_t quot = 0, rem = 0;
    for (int i = 63; i >= 0; --i) {
        rem = (rem << 1) | ((num >> i) & 1ULL);
        if (rem >= den) {
            rem -= den;
            quot |= (1ULL << i);
        }
    }
    if (rem_out) *rem_out = rem;
    return quot;
}

uint64_t __udivdi3(uint64_t num, uint64_t den) {
    return __udivmoddi4(num, den, NULL);
}

uint64_t __umoddi3(uint64_t num, uint64_t den) {
    uint64_t rem = 0;
    (void)__udivmoddi4(num, den, &rem);
    return rem;
}

int64_t __divdi3(int64_t num, int64_t den) {
    bool neg = (num < 0) ^ (den < 0);
    uint64_t un = num < 0 ? (uint64_t)(-num) : (uint64_t)num;
    uint64_t ud = den < 0 ? (uint64_t)(-den) : (uint64_t)den;
    uint64_t q = __udivmoddi4(un, ud, NULL);
    return neg ? -(int64_t)q : (int64_t)q;
}

int64_t __moddi3(int64_t num, int64_t den) {
    bool neg = (num < 0);
    uint64_t un = num < 0 ? (uint64_t)(-num) : (uint64_t)num;
    uint64_t ud = den < 0 ? (uint64_t)(-den) : (uint64_t)den;
    uint64_t r = 0;
    (void)__udivmoddi4(un, ud, &r);
    return neg ? -(int64_t)r : (int64_t)r;
}
