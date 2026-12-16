#ifndef LINUX_READLINKAT_H
#define LINUX_READLINKAT_H

#include <stddef.h>

long sys_readlinkat(int fd, const char* path, char* buf, size_t count);

#endif // LINUX_READLINKAT_H
