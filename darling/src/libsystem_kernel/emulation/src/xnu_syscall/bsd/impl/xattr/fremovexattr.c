#include <darling/emulation/xnu_syscall/bsd/impl/xattr/fremovexattr.h>
#include <darling/emulation/xnu_syscall/bsd/impl/xattr/xattr_utils.h>
#include <darling/emulation/xnu_syscall/bsd/helper/xattr/xattr_store.h>

#include <darling/emulation/common/base.h>
#include <darling/emulation/conversion/errno.h>

long sys_fremovexattr(int fd, const char* name, int options)
{
	struct xattr_target target;

	target.fd = fd;
	target.dfd = -100;
	target.path = NULL;
	target.nofollow = 0;

	return xattr_store_remove(&target, name, options);
}
