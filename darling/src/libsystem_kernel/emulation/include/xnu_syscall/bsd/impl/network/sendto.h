#ifndef LINUX_SENDTO_H
#define LINUX_SENDTO_H

#include <stdbool.h>

long sys_sendto(int fd, const void* buffer, unsigned long length,
		int flags, const void* sockaddr, int socklen);
long sys_sendto_nocancel(int fd, const void* buffer, unsigned long length,
		int flags, const void* sockaddr, int socklen);

// one attempt, which may send a part
long sys_sendto_once(int fd, const void* buffer, unsigned long length,
		int flags, const void* sockaddr, int socklen, bool cancelable);

#define LINUX_SYS_SENDTO	11

#endif // LINUX_SENDTO_H
