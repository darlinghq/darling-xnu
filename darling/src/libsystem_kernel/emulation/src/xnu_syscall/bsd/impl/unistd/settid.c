#include <darling/emulation/xnu_syscall/bsd/impl/unistd/settid.h>

#include <stddef.h>

#include <darling/emulation/common/base.h>
#include <darling/emulation/conversion/errno.h>
#include <darling/emulation/xnu_syscall/bsd/impl/unistd/getuid.h>

#include <darlingserver/rpc.h>

int __identity_assumed = 0;

// the server holds one identity per process, so the ids to go back to are kept here
static int32_t process_uid, process_gid;

long sys_settid(int uid, int gid)
{
	// KAUTH_UID_NONE gives the identity up; -101 is not an id to store
	int revert = uid == -101;

	if (revert) {
		if (!__identity_assumed) {
			// another thread gave the identity up; this one still has its capabilities to get back
			int32_t current;
			__getuidgid(&current, NULL);
			__apply_guest_uid(current);
			return 0;
		}
		uid = process_uid;
		gid = process_gid;
	} else if (!__identity_assumed) {
		__getuidgid(&process_uid, &process_gid);
	}
	long ret = __setuidgid(uid, gid);
	if (ret >= 0)
		__identity_assumed = !revert;
	return ret;
}
