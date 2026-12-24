#pragma once
#include <sys/types.h>
struct stat { int st_mode; off_t st_size; long st_mtime; };
int fstat(int fd, struct stat *st);
int stat(const char *path, struct stat *st);
int mkdir(const char *path, mode_t mode);
