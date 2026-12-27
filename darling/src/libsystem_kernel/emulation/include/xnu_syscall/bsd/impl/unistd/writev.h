#ifndef LINUX_WRITEV_H
#define LINUX_WRITEV_H

#include <stdbool.h>
#include <stdint.h>

struct iovec;

long sys_writev(int fd, struct iovec* iovp, unsigned int len);
long sys_writev_nocancel(int fd, struct iovec* iovp, unsigned int len);

#define IOVEC_NO_SOCKET (-1)
// For a call that wrote `done` bytes of the vector: if only signals that the application does not see came since
// `interruptions` (sigexc_interruptions()), they may have cut it short, and the rest is written, with send() and the
// flags given, or with write() for IOVEC_NO_SOCKET. Returns the total.
long iovec_write_rest(int fd, const struct iovec* iov, long count, long done, int flags, bool cancelable,
		uintptr_t interruptions);

#endif // LINUX_WRITEV_H
