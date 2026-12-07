// Copyright (C) 2026 Lubos Dolezel
#include <darling/emulation/conversion/iovec.h>

#ifdef LINUX_ABI_GUEST_BIG_ENDIAN

#include <sys/errno.h>

extern void* malloc(__SIZE_TYPE__ size);
extern void free(void* ptr);

// struct iovec of the guest, in its byte order
struct guest_iovec
{
	void* iov_base;
	__SIZE_TYPE__ iov_len;
};

int iovec_to_linux(const struct iovec* iov, long count, struct linux_iovec_copy* copy, void** out)
{
	const struct guest_iovec* guest = (const struct guest_iovec*)iov;
	struct linux_iovec* converted = copy->stack;

	copy->heap = 0;
	*out = (void*)iov;
	if (iov == 0 || count <= 0 || count > LINUX_UIO_MAXIOV)
		return 0;

	if (count > LINUX_IOVEC_STACK)
	{
		converted = malloc(count * sizeof(*converted));
		if (converted == 0)
			return -ENOMEM;
		copy->heap = converted;
	}

	for (long i = 0; i < count; i++)
	{
		converted[i].iov_base = (unsigned long)guest[i].iov_base;
		converted[i].iov_len = guest[i].iov_len;
	}
	*out = converted;
	return 0;
}

void iovec_linux_release(struct linux_iovec_copy* copy)
{
	if (copy->heap != 0)
		free(copy->heap);
}

#endif
