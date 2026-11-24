#ifndef _DOOM_UNISTD_H
#define _DOOM_UNISTD_H
#include <stddef.h>
#include <stdint.h>
#define F_OK 0
#define R_OK 4
#define W_OK 2
#define X_OK 1
int access(const char *pathname, int mode);
int isatty(int fd);
#endif
