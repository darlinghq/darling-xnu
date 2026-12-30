#include <darling/emulation/xnu_syscall/bsd/impl/unistd/gettid.h>

#include <stddef.h>
#include <sys/errno.h>

#include <darling/emulation/common/base.h>
#include <darling/emulation/common/simple.h>
#include <darling/emulation/xnu_syscall/bsd/impl/unistd/getuid.h>
#include <darling/emulation/xnu_syscall/bsd/impl/unistd/settid.h>

#include <darlingserver/rpc.h>

// gettid gives the identity that settid assumed; without one it fails with ESRCH, whatever the pointers are, as
// pthread_getugid_np(3) documents and macOS 26.7.3 does. Darling's settid acts on the whole process.
long sys_gettid(int* uid, int* gid)
{
	if (!__identity_assumed)
		return -ESRCH;
	__getuidgid(uid, gid);
	return 0;
}
