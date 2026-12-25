// Copyright (C) 2026 Lubos Dolezel
// Routing sockets (route(4)): RTM_GET of the loopback address and of the default route, the
// answer being there as soon as write(2) returns, RTM_GET_SILENT, and the answers to messages that
// cannot be carried out. See route-socket-get.md.
#include <errno.h>
#include <fcntl.h>
#include <net/if_dl.h>
#include <net/if_types.h>
#include <net/route.h>
#include <netinet/in.h>
#include <poll.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#ifndef RTM_GET_SILENT
#define RTM_GET_SILENT 0x11 // private in the SDK (xnu bsd/net/route.h)
#endif

#define ROUNDUP(length) ((length) > 0 ? (1 + (((length) - 1) | (sizeof(uint32_t) - 1))) : sizeof(uint32_t))

static int failures;
static int sequence;

static void check(const char *name, int ok)
{
	printf("%s: %s\n", ok ? "PASS" : "FAIL", name);
	if (!ok)
		failures++;
}

struct message {
	struct rt_msghdr header;
	char space[512];
};

// Writes a message and reads the answer with the same sequence number. Returns the length of the
// answer, or -1 when none came. *written gets the result of write(2).
static int written_errno;

static ssize_t exchange(int fd, struct message *message, ssize_t *written)
{
	int seq = ++sequence;
	message->header.rtm_seq = seq;
	*written = write(fd, message, message->header.rtm_msglen);
	written_errno = *written < 0 ? errno : 0;
	struct pollfd poller = { .fd = fd, .events = POLLIN };
	while (poll(&poller, 1, 2000) == 1) {
		ssize_t length = read(fd, message, sizeof(*message));
		if (length < (ssize_t)sizeof(struct rt_msghdr))
			return -1;
		if (message->header.rtm_seq == seq && message->header.rtm_pid == getpid())
			return length;
	}
	return -1;
}

// Writes a message and reads the answer without waiting: the kernel answers within write(2).
// Returns the length read, or -1 with errno.
static ssize_t exchange_now(int fd, struct message *message)
{
	int seq = ++sequence;
	message->header.rtm_seq = seq;
	if (write(fd, message, message->header.rtm_msglen) < 0)
		return -1;
	int flags = fcntl(fd, F_GETFL);
	fcntl(fd, F_SETFL, flags | O_NONBLOCK);
	ssize_t length;
	do
		length = read(fd, message, sizeof(*message));
	while (length >= (ssize_t)sizeof(struct rt_msghdr) && message->header.rtm_seq != seq);
	int saved = errno;
	fcntl(fd, F_SETFL, flags);
	errno = saved;
	return length;
}

static void request(struct message *message, int type, const struct sockaddr *destination, int addrs)
{
	memset(message, 0, sizeof(*message));
	char *cursor = message->space;
	if (destination) {
		memcpy(cursor, destination, destination->sa_len);
		cursor += ROUNDUP(destination->sa_len);
	}
	if (addrs & RTA_IFP) {
		struct sockaddr_dl *link = (struct sockaddr_dl *)cursor;
		link->sdl_len = sizeof(*link);
		link->sdl_family = AF_LINK;
		cursor += ROUNDUP(sizeof(*link));
	}
	message->header.rtm_msglen = cursor - (char *)message;
	message->header.rtm_version = RTM_VERSION;
	message->header.rtm_type = type;
	message->header.rtm_addrs = addrs;
	message->header.rtm_pid = getpid();
}

// The sockaddr of an address bit in an answer, or NULL.
static const struct sockaddr *address(const struct message *message, ssize_t length, int bit)
{
	const char *cursor = message->space, *end = (const char *)message + length;
	for (int index = 0; index < RTAX_MAX && cursor < end; index++) {
		if (!(message->header.rtm_addrs & (1 << index)))
			continue;
		const struct sockaddr *sa = (const struct sockaddr *)cursor;
		if (index == bit)
			return sa;
		cursor += ROUNDUP(sa->sa_len);
	}
	return NULL;
}

static struct sockaddr_in ipv4(in_addr_t value)
{
	struct sockaddr_in sin = { .sin_len = sizeof(sin), .sin_family = AF_INET };
	sin.sin_addr.s_addr = htonl(value);
	return sin;
}

int main(void)
{
	int fd = socket(PF_ROUTE, SOCK_RAW, 0);
	check("socket(PF_ROUTE, SOCK_RAW) succeeds", fd >= 0);
	if (fd < 0)
		return 1;
	int other = socket(PF_ROUTE, SOCK_DGRAM, 0);
	check("socket(PF_ROUTE, SOCK_DGRAM) fails with EPROTONOSUPPORT", other < 0 && errno == EPROTONOSUPPORT);
	if (other >= 0)
		close(other);

	struct message message;
	ssize_t written, length;
	struct sockaddr_in loopback = ipv4(INADDR_LOOPBACK);

	request(&message, RTM_GET, (struct sockaddr *)&loopback, RTA_DST | RTA_IFP);
	length = exchange(fd, &message, &written);
		check("RTM_GET of 127.0.0.1 is answered", length > 0);
	if (length > 0) {
		check("the answer is RTM_GET without an error", message.header.rtm_type == RTM_GET && message.header.rtm_errno == 0);
		check("the answer has the length it says", message.header.rtm_msglen == length);
		check("the route is up and the answer done",
			(message.header.rtm_flags & (RTF_UP | RTF_DONE)) == (RTF_UP | RTF_DONE));
		check("the loopback route is a host route", (message.header.rtm_flags & RTF_HOST) != 0);
		const struct sockaddr *dst = address(&message, length, RTAX_DST);
		check("the destination is 127.0.0.1", dst && dst->sa_family == AF_INET &&
			((const struct sockaddr_in *)dst)->sin_addr.s_addr == htonl(INADDR_LOOPBACK));
		const struct sockaddr_dl *ifp = (const struct sockaddr_dl *)address(&message, length, RTAX_IFP);
		check("the interface is a loopback interface with a name", ifp && ifp->sdl_family == AF_LINK &&
			ifp->sdl_type == IFT_LOOP && ifp->sdl_nlen > 0);
		check("the interface index is in the header", ifp && ifp->sdl_index == message.header.rtm_index &&
			message.header.rtm_index != 0);
		const struct sockaddr *ifa = address(&message, length, RTAX_IFA);
		check("the interface address is 127.0.0.1", ifa && ifa->sa_family == AF_INET &&
			((const struct sockaddr_in *)ifa)->sin_addr.s_addr == htonl(INADDR_LOOPBACK));
	}

	// The answer can be read as soon as write(2) has returned, without waiting.
	request(&message, RTM_GET, (struct sockaddr *)&loopback, RTA_DST);
	length = exchange_now(fd, &message);
	check("RTM_GET is answered before write(2) returns", length > 0 && message.header.rtm_type == RTM_GET &&
		message.header.rtm_errno == 0);

	// RTM_GET_SILENT, which the reachability APIs use, is answered as RTM_GET, also before write(2) returns.
	request(&message, RTM_GET_SILENT, (struct sockaddr *)&loopback, RTA_DST | RTA_IFP);
	length = exchange_now(fd, &message);
	check("RTM_GET_SILENT of 127.0.0.1 is answered before write(2) returns", length > 0);
	if (length > 0) {
		check("the answer is RTM_GET without an error", message.header.rtm_type == RTM_GET && message.header.rtm_errno == 0);
		check("the route is up and the answer done",
			(message.header.rtm_flags & (RTF_UP | RTF_DONE)) == (RTF_UP | RTF_DONE));
		const struct sockaddr_dl *ifp = (const struct sockaddr_dl *)address(&message, length, RTAX_IFP);
		check("the interface is the loopback interface", ifp && ifp->sdl_family == AF_LINK && ifp->sdl_type == IFT_LOOP);
	}

	// The unspecified address finds the default route, when there is one.
	struct sockaddr_in any = ipv4(INADDR_ANY);
	request(&message, RTM_GET, (struct sockaddr *)&any, RTA_DST | RTA_IFP);
	length = exchange(fd, &message, &written);
	check("RTM_GET of 0.0.0.0 is answered", length > 0);
	if (length > 0 && message.header.rtm_errno == ESRCH) {
		printf("SKIP: there is no default route\n");
	} else if (length > 0) {
		check("0.0.0.0 finds a route through a gateway", message.header.rtm_errno == 0 &&
			(message.header.rtm_flags & (RTF_UP | RTF_GATEWAY | RTF_DONE)) == (RTF_UP | RTF_GATEWAY | RTF_DONE));
		const struct sockaddr *dst = address(&message, length, RTAX_DST);
		check("its destination is 0.0.0.0", dst && dst->sa_family == AF_INET &&
			((const struct sockaddr_in *)dst)->sin_addr.s_addr == 0);
		const struct sockaddr *gateway = address(&message, length, RTAX_GATEWAY);
		check("its gateway is an IPv4 address", gateway && gateway->sa_family == AF_INET &&
			((const struct sockaddr_in *)gateway)->sin_addr.s_addr != 0);
		const struct sockaddr *mask = address(&message, length, RTAX_NETMASK);
		check("its netmask is empty", mask && mask->sa_len == 0);
		const struct sockaddr_dl *ifp = (const struct sockaddr_dl *)address(&message, length, RTAX_IFP);
		check("its interface has a name", ifp && ifp->sdl_family == AF_LINK && ifp->sdl_nlen > 0);
	}

	// Messages that cannot be carried out come back with rtm_errno; macOS also fails the write.
	request(&message, RTM_GET, (struct sockaddr *)&loopback, RTA_DST);
	message.header.rtm_version = RTM_VERSION + 1;
	length = exchange(fd, &message, &written);
	check("a wrong version comes back with EPROTONOSUPPORT", length > 0 &&
		message.header.rtm_errno == EPROTONOSUPPORT && (written > 0 || written_errno == EPROTONOSUPPORT));

	request(&message, RTM_GET, NULL, 0);
	length = exchange(fd, &message, &written);
	check("RTM_GET without a destination comes back with EINVAL", length > 0 && message.header.rtm_errno == EINVAL &&
		(written > 0 || written_errno == EINVAL));

	if (getuid() != 0) {
		request(&message, RTM_ADD, (struct sockaddr *)&loopback, RTA_DST);
		length = exchange(fd, &message, &written);
		check("RTM_ADD of an unprivileged process comes back with EPERM", length > 0 &&
			message.header.rtm_errno == EPERM && (written > 0 || written_errno == EPERM));
	}

	close(fd);
	printf("%s\n", failures ? "FAILED" : "ALL PASSED");
	return failures != 0;
}
