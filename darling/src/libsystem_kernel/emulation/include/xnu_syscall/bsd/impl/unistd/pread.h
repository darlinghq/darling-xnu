#ifndef LINUX_PREAD_H
#define LINUX_PREAD_H

#include <stddef.h>

long sys_pread(int fd, void* mem, size_t len, long long ofs);
long sys_pread_nocancel(int fd, void* mem, size_t len, long long ofs);

#endif // LINUX_PREAD_H
