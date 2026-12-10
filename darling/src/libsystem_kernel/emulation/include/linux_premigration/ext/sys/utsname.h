#ifndef EXT_UNAME_H
#define EXT_UNAME_H


#include <darling/emulation/common/linux_abi.h>

#define LINUX_UTSNAME_LENGTH 65

LINUX_ABI_BEGIN
struct linux_utsname
{
	char sysname[LINUX_UTSNAME_LENGTH];
	char nodename[LINUX_UTSNAME_LENGTH];
	char release[LINUX_UTSNAME_LENGTH];
	char version[LINUX_UTSNAME_LENGTH];
	char machine[LINUX_UTSNAME_LENGTH];
	char domainname[LINUX_UTSNAME_LENGTH];
};
LINUX_ABI_END

int __linux_uname(struct linux_utsname* p);

#endif // EXT_UNAME_H
