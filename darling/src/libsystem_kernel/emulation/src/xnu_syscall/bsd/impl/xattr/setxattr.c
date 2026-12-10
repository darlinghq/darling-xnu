#include <darling/emulation/xnu_syscall/bsd/impl/xattr/setxattr.h>
#include <darling/emulation/xnu_syscall/bsd/impl/xattr/xattr_utils.h>
#include <darling/emulation/xnu_syscall/bsd/helper/xattr/xattr_store.h>

#include <darling/emulation/common/base.h>
#include <darling/emulation/conversion/errno.h>
#include <darling/emulation/linux_premigration/vchroot_expand.h>
#include <darling/emulation/common/bsdthread/per_thread_wd.h>

long sys_setxattr(const char* path, const char* name, const void* value,
		unsigned long size, unsigned int pos, int options)
{
	int ret;
	struct vchroot_expand_args vc;
	struct xattr_target target;

	vc.flags = (options & DARWIN_XATTR_NOFOLLOW) ? 0 : VCHROOT_FOLLOW;
	vc.dfd = get_perthread_wd();

	__simple_snprintf(vc.path, sizeof(vc.path), "%s", path);
	ret = vchroot_expand(&vc);

	if (ret < 0)
		return errno_linux_to_bsd(ret);

	target.fd = -1;
	target.dfd = vc.dfd;
	target.path = vc.path;
	target.nofollow = (options & DARWIN_XATTR_NOFOLLOW) != 0;

	return xattr_store_set(&target, name, value, size, pos, options);
}
