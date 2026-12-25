#ifndef LINUX_READ_H
#define LINUX_READ_H

#include <stddef.h>

long sys_read(int fd, void* mem, size_t len);
long sys_read_nocancel(int fd, void* mem, size_t len);

#endif // LINUX_READ_H
