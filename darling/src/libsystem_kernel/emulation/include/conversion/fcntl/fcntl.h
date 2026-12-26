#ifndef DARLING_CONVERSION_FCNTL_FCNTL
#define DARLING_CONVERSION_FCNTL_FCNTL


#include <darling/emulation/common/linux_abi.h>

enum {
	LINUX_F_DUPFD = 0,
	LINUX_F_GETFD,
	LINUX_F_SETFD,
	LINUX_F_GETFL,
	LINUX_F_SETFL,
	LINUX_F_GETLK,
	LINUX_F_SETLK,
	LINUX_F_SETLKW,
	LINUX_F_SETOWN,
	LINUX_F_GETOWN,
	LINUX_F_SETSIG,
	LINUX_F_GETSIG,
	LINUX_F_GETLK64,
	LINUX_F_SETLK64,
	LINUX_F_SETLKW64,
	LINUX_F_SETOWN_EX,
	LINUX_F_GETOWN_EX,
	LINUX_F_GETOWNER_UIDS,
	LINUX_F_OFD_GETLK = 36,
	LINUX_F_OFD_SETLK,
	LINUX_F_OFD_SETLKW,
	LINUX_F_DUPFD_CLOEXEC = 1030,
	LINUX_F_ADD_SEALS = 1033,
	LINUX_F_GET_SEALS = 1034,
};

// memfd seals (F_ADD_SEALS)
enum {
	LINUX_F_SEAL_SEAL = 0x0001,
	LINUX_F_SEAL_SHRINK = 0x0002,
	LINUX_F_SEAL_GROW = 0x0004,
	LINUX_F_SEAL_WRITE = 0x0008,
};

// memfd_create() flags
enum {
	LINUX_MFD_CLOEXEC = 0x0001,
	LINUX_MFD_ALLOW_SEALING = 0x0002,
};

// enum {
// 	F_DUPFD = 0,
// 	F_GETFD,
// 	F_SETFD,
// 	F_GETFL,
// 	F_SETFL,
// 	F_GETOWN,
// 	F_SETOWN,
// 	F_GETLK,
// 	F_SETLK,
// 	F_SETLKW,
// 	F_SETLKWTIMEOUT,
// 	F_FLUSH_DATA = 40,
// 	F_CHKCLEAN,
// 	F_PREALLOCATE,
// 	F_SETSIZE,
// 	F_RDADVISE,
// 	F_RDAHEAD,
// 	F_GETPATH = 50,
// 	F_FULLFSYNC = 51,
// 	F_DUPFD_CLOEXEC = 67,
// 	F_CHECK_LV = 98,
// };

enum {
	LINUX_F_RDLCK = 0,
	LINUX_F_WRLCK,
	LINUX_F_UNLCK,
};

// enum {
// 	F_RDLCK = 1,
// 	F_UNLCK,
// 	F_WRLCK,
// };

// Darwin lock commands (bsd/sys/fcntl.h); the F_OFD_* ones are PRIVATE there, so the SDK lacks them
#ifndef F_SETLKWTIMEOUT
#	define F_SETLKWTIMEOUT 10
#endif
#ifndef F_OFD_SETLK
#	define F_OFD_SETLK 90
#	define F_OFD_SETLKW 91
#	define F_OFD_GETLK 92
#	define F_OFD_SETLKWTIMEOUT 93
#endif
#define F_OFD_GETLKPID 94 // outside the guard: F_OFD_SETLK is public now, this one is still PRIVATE

// PRIVATE in bsd/sys/fcntl.h as well
#ifndef F_SETCONFINED
#	define F_SETCONFINED 95
#	define F_GETCONFINED 96
#endif

#ifndef FD_CLOEXEC
#   define FD_CLOEXEC 1
#endif
#ifndef FD_CLOFORK
#   define FD_CLOFORK 2
#endif

struct bsd_flock {
	long long l_start;
	long long l_len;
	int l_pid;
	short l_type;
	short l_whence;
};

// struct flocktimeout (bsd/sys/fcntl.h): the timeout is a struct timespec
struct bsd_flocktimeout {
	struct bsd_flock fl;
	long tv_sec;
	long tv_nsec;
};

LINUX_ABI_BEGIN
struct linux_flock {
	short int l_type;
	short int l_whence;
	long int l_start;
	long int l_len;
	int l_pid;
};

// struct flock64: what fcntl64 reads and writes for the F_OFD_* commands, 64-bit offsets on every architecture
struct linux_flock64 {
	short int l_type;
	short int l_whence;
	long long l_start;
	long long l_len;
	int l_pid;
};
LINUX_ABI_END

#endif // DARLING_CONVERSION_FCNTL_FCNTL
