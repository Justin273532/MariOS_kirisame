#ifndef _USERLIB_H
#define _USERLIB_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include "header/user/syscall.h"
#include "header/stdlib/string.h"

#define U_COLOR_DARK_GRAY 0x08u
#define U_COLOR_BLUE      0x09u
#define U_COLOR_GREEN     0x0Au
#define U_COLOR_CYAN      0x0Bu
#define U_COLOR_RED       0x0Cu
#define U_COLOR_MAGENTA   0x0Du
#define U_COLOR_YELLOW    0x0Eu
#define U_COLOR_WHITE     0x0Fu

/* Dynamic User-Space Heap (backed by SYS_SBRK) */
void *umalloc(size_t size);
void *ucalloc(size_t nmemb, size_t size);
void *urealloc(void *ptr, size_t size);
void  ufree(void *ptr);

/* String & formatting helpers */
uint32_t u_strlen(const char *s);
bool     u_streq(const char *a, const char *b);
bool     u_strstarts(const char *s, const char *prefix);
bool     u_strends(const char *s, const char *suffix);
void     u_putc_color(char c, uint8_t color);
void     u_putc(char c);
void     u_puts_len(const char *s, uint32_t len, uint8_t color);
void     u_puts_color(const char *s, uint8_t color);
void     u_puts(const char *s);
void     u_put_u32(uint32_t val, uint8_t color);
void     u_put_hex(uint32_t val, uint8_t color);
bool     u_parse_u32(const char *s, uint32_t *out);
bool     u_parse_ipv4(const char *s, uint32_t *out_be);
void     u_put_ipv4(uint32_t ip_be, uint8_t color);

/* MariFS user helpers */
int32_t  u_fs_lookup(uint32_t parent, const char *name, struct MariFSDirItem *item);
int32_t  u_fs_list(uint32_t parent, uint32_t index, struct MariFSDirItem *item);
int32_t  u_fs_parent_path(uint32_t cwd, const char *path, uint32_t *parent_out, char name_out[256]);
int32_t  u_fs_resolve(uint32_t cwd, const char *path, struct MariFSDirItem *item);
uint8_t *u_fs_read_all(uint32_t cwd, const char *path, uint32_t *size_out);
int32_t  u_fs_write_file(uint32_t parent, const char *name, const void *data, uint32_t size, bool replace);
uint8_t *u_read_all_stdin(uint32_t *size_out);

#endif
