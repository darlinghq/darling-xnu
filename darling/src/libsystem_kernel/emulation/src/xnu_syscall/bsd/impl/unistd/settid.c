#include <darling/emulation/xnu_syscall/bsd/impl/unistd/settid.h>

#include <stddef.h>

#include <darling/emulation/common/base.h>
#include <darling/emulation/conversion/errno.h>
#include <darling/emulation/xnu_syscall/bsd/impl/unistd/getuid.h>

#include <darlingserver/rpc.h>

int __identity_assumed = 0;

long sys_settid(int uid, int gid)
{
	long ret = __setuidgid(uid, gid);
	// KAUTH_UID_NONE gives the identity up
	if (ret >= 0)
		__identity_assumed = uid != -101;
	return ret;
}
