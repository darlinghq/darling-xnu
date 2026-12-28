#include <darling/emulation/xnu_syscall/bsd/impl/unistd/gettid.h>

#include <stddef.h>
#include <stdint.h>
#include <sys/errno.h>

#include <darling/emulation/common/base.h>
#include <darling/emulation/common/simple.h>
#include <darling/emulation/linux_premigration/linux-syscalls/linux.h>
#include <darling/emulation/xnu_syscall/bsd/impl/unistd/getuid.h>

#include <darlingserver/rpc.h>

static int ptr_is_mapped(const void* p)
{
	unsigned char vec = 0;
	uintptr_t addr = (uintptr_t)p;
	if (addr < 4096)
		return 0;
	return LINUX_SYSCALL(__NR_mincore, addr & ~(uintptr_t)4095, 4096, &vec) == 0;
}

long sys_gettid(int* uid, int* gid)
{
	if (!ptr_is_mapped(uid) || !ptr_is_mapped(gid))
		return -EFAULT;
	__getuidgid(uid, gid);
	return 0;
}
