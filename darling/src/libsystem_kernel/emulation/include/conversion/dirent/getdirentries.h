#ifndef DARLING_CONVERSION_DIRENT_GETDIRENTRIES
#define DARLING_CONVERSION_DIRENT_GETDIRENTRIES


#include <darling/emulation/common/linux_abi.h>

LINUX_ABI_BEGIN
struct linux_dirent64
{
	unsigned long long d_ino;
	unsigned long long d_off;
	unsigned short d_reclen;
	unsigned char d_type;
	char d_name[];
};
LINUX_ABI_END

struct bsd_dirent
{
	unsigned int d_ino;
	unsigned short d_reclen;
	unsigned char d_type;
	unsigned char d_namlen;
	char d_name[];
};

struct bsd_dirent64
{
	unsigned long long d_ino;
	unsigned long long d_seekoff;
	unsigned short d_reclen;
	unsigned short d_namlen;
	unsigned char d_type;
	char d_name[];
};

#endif // DARLING_CONVERSION_DIRENT_GETDIRENTRIES
