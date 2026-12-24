#pragma once
#include <sys/types.h>
#define R_OK 4
#define W_OK 2
#define X_OK 1
#define F_OK 0
#ifndef SEEK_SET
#define SEEK_SET 0
#define SEEK_CUR 1
#define SEEK_END 2
#endif
int read(int fd, void *p, size_t n);
int write(int fd, const void *p, size_t n);
int close(int fd);
off_t lseek(int fd, off_t off, int whence);
int access(const char *path, int mode);
int unlink(const char *path);
unsigned sleep(unsigned s);
int usleep(unsigned us);
int isatty(int fd);
char *getcwd(char *s, size_t n);
int getpid(void);
