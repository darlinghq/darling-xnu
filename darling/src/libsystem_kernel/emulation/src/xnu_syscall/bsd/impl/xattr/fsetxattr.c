#include <darling/emulation/xnu_syscall/bsd/helper/xattr/rsrc_fork.h>
#include <sys/errno.h>
#include <darling/emulation/xnu_syscall/bsd/impl/xattr/fsetxattr.h>
#include <darling/emulation/xnu_syscall/bsd/impl/xattr/xattr_utils.h>
#include <darling/emulation/xnu_syscall/bsd/helper/xattr/xattr_store.h>

#include <darling/emulation/common/base.h>
#include <darling/emulation/conversion/errno.h>

long sys_fsetxattr(int fd, const char* name, const void* value,
		unsigned long size, unsigned int pos, int options)
{
	struct xattr_target target;

	target.fd = fd;
	target.dfd = -100;
	target.path = NULL;
	target.nofollow = 0;

	if (rsrc_fork_count && rsrc_fork_is(fd))
		return -EPERM;

	return xattr_store_set(&target, name, value, size, pos, options);
}
