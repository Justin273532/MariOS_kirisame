#ifndef _DOOM_SYS_STAT_H
#define _DOOM_SYS_STAT_H
#include <sys/types.h>
struct stat {
    uint32_t st_mode;
    uint32_t st_size;
};
#define S_IFMT  0170000
#define S_IFDIR 0040000
#define S_IFREG 0100000
#define S_ISDIR(m) (((m) & S_IFMT) == S_IFDIR)
int mkdir(const char *path, mode_t mode);
int stat(const char *path, struct stat *buf);
#endif
