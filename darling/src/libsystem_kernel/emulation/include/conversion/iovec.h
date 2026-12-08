// Copyright (C) 2026 Lubos Dolezel
#ifndef DARLING_CONVERSION_IOVEC_H
#define DARLING_CONVERSION_IOVEC_H

#include <darling/emulation/common/linux_abi.h>

// An I/O vector as Linux reads it: the vectors of readv(), writev(), preadv() and pwritev(), and the msg_iov of
// sendmsg() and recvmsg()
LINUX_ABI_BEGIN
struct linux_iovec
{
	LINUX_PTR(void*) iov_base;
	unsigned long iov_len;
};
LINUX_ABI_END

// The most vectors Linux takes in one call (UIO_MAXIOV); IOV_MAX is the same on macOS
#define LINUX_UIO_MAXIOV 1024

// Vectors up to this count are converted on the stack
#define LINUX_IOVEC_STACK 16

struct iovec;

// Room for the converted vectors of one call
struct linux_iovec_copy
{
	struct linux_iovec stack[LINUX_IOVEC_STACK];
	struct linux_iovec* heap;
};

#ifdef LINUX_ABI_GUEST_BIG_ENDIAN

// Sets *out to the count vectors at iov in the layout and byte order Linux reads them, kept in copy (and in memory
// that iovec_linux_release() frees). A count Linux refuses (none, below zero or above LINUX_UIO_MAXIOV) and a NULL
// iov are not converted: *out is iov, for Linux to fail the call as it does. Returns 0, or -ENOMEM.
int iovec_to_linux(const struct iovec* iov, long count, struct linux_iovec_copy* copy, void** out);
void iovec_linux_release(struct linux_iovec_copy* copy);

#else

// struct iovec is the Linux one
static inline int iovec_to_linux(const struct iovec* iov, long count, struct linux_iovec_copy* copy, void** out)
{
	(void)count;
	(void)copy;
	*out = (void*)iov;
	return 0;
}

static inline void iovec_linux_release(struct linux_iovec_copy* copy)
{
	(void)copy;
}

#endif

#endif // DARLING_CONVERSION_IOVEC_H
