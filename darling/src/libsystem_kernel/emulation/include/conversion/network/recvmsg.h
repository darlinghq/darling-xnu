#ifndef DARLING_CONVERSION_NETWORK_RECVMSG
#define DARLING_CONVERSION_NETWORK_RECVMSG


#include <darling/emulation/common/linux_abi.h>

#include <stdint.h>
#include <stddef.h>

typedef uint32_t linux_socklen_t;

struct iovec;
struct bsd_msghdr
{
	void* msg_name;
	uint32_t msg_namelen;
	struct iovec* msg_iov;
	int msg_iovlen;
	void* msg_control;
	uint32_t msg_controllen;
	int msg_flags;
};

LINUX_ABI_BEGIN
struct linux_msghdr
{
	LINUX_PTR(void*) msg_name;
	linux_socklen_t msg_namelen;
	LINUX_PTR(struct iovec*) msg_iov;
	size_t msg_iovlen;
	LINUX_PTR(void*) msg_control;
	size_t msg_controllen;
	int msg_flags;
};
LINUX_ABI_END

struct bsd_cmsghdr
{
	uint32_t cmsg_len;
	int cmsg_level;
	int cmsg_type;
	unsigned char cmsg_data[];
};

LINUX_ABI_BEGIN
struct linux_cmsghdr
{
	size_t cmsg_len;
	int cmsg_level;
	int cmsg_type;
	unsigned char cmsg_data[];
};
LINUX_ABI_END

int socket_level_bsd_to_linux(int level);
int socket_level_linux_to_bsd(int level);

#define LINUX_SYS_RECVMSG	17

#define BSD_CMSG_ALIGN(len) (((len) + sizeof(uint32_t) - 1) & (size_t)~(sizeof(uint32_t) - 1))
#define BSD_CMSG_SPACE(len) (BSD_CMSG_ALIGN(sizeof(struct bsd_cmsghdr)) + BSD_CMSG_ALIGN(len))
#define BSD_CMSG_LEN(len) (BSD_CMSG_ALIGN(sizeof(struct bsd_cmsghdr)) + (len))

#define LINUX_CMSG_ALIGN(len) (((len) + sizeof(size_t) - 1) & (size_t)~(sizeof(size_t) - 1))
#define LINUX_CMSG_SPACE(len) (LINUX_CMSG_ALIGN(sizeof(struct linux_cmsghdr)) + LINUX_CMSG_ALIGN(len))
#define LINUX_CMSG_LEN(len) (LINUX_CMSG_ALIGN(sizeof(struct linux_cmsghdr)) + (len))

#define LINUX_BSD_CMSGHDR_SIZE_DIFFERENCE (sizeof(struct linux_cmsghdr) - sizeof(struct bsd_cmsghdr))

#endif // DARLING_CONVERSION_NETWORK_RECVMSG