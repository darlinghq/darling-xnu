#ifndef LINUX_FREADLINK_H
#define LINUX_FREADLINK_H

#include <stddef.h>

long sys_freadlink(int fd, char* buf, size_t count);

#endif // LINUX_FREADLINK_H
