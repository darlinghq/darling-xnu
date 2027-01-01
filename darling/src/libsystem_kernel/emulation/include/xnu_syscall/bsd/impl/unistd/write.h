#ifndef LINUX_WRITE_H
#define LINUX_WRITE_H

#include <stdbool.h>

long sys_write(int fd, const void* mem, int len);
long sys_write_nocancel(int fd, const void* mem, int len);

// one attempt, which may write a part
long sys_write_once(int fd, const void* mem, int len, bool cancelable);

#endif // LINUX_WRITE_H
