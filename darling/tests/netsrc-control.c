// Copyright (C) 2026 Lubos Dolezel
// The com.apple.netsrc kernel control answers which source address and interface a destination
// would use, with the RFC 6724 labels and precedences. See netsrc-control.md.
#include <arpa/inet.h>
#include <errno.h>
#include <net/if.h>
#include <netinet/in.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/kern_control.h>
#include <sys/socket.h>
#include <sys/sys_domain.h>
#include <unistd.h>

// The request and the version 2 reply, as the control's clients send and read them (xnu net/netsrc.h).
struct request {
	uint32_t version;
	uint32_t ifscope;
	union {
		struct sockaddr_in v4;
		struct sockaddr_in6 v6;
	} destination;
};

struct reply {
	union {
		struct sockaddr_in v4;
		struct sockaddr_in6 v6;
	} source;
	uint32_t min_rtt;
	uint32_t connection_attempts;
	uint32_t connection_successes;
	uint32_t flags;
	uint16_t label;
	uint16_t precedence;
	uint16_t destination_label;
	uint16_t destination_precedence;
	uint16_t ifindex;
	uint16_t padding;
};

#define FLAG_ROUTEABLE 0x20
#define FLAG_DIRECT 0x40

static int failures;

static void check(const char *name, int ok)
{
	printf("%s: %s\n", ok ? "PASS" : "FAIL", name);
	if (!ok)
		failures++;
}

static int ask(int fd, unsigned version, int family, const char *text, struct reply *answer, ssize_t *sent, int *error)
{
	struct request message;
	memset(&message, 0, sizeof(message));
	message.version = version;
	if (family == AF_INET) {
		message.destination.v4.sin_len = sizeof(message.destination.v4);
		message.destination.v4.sin_family = AF_INET;
		inet_pton(AF_INET, text, &message.destination.v4.sin_addr);
	} else if (family == AF_INET6) {
		message.destination.v6.sin6_len = sizeof(message.destination.v6);
		message.destination.v6.sin6_family = AF_INET6;
		inet_pton(AF_INET6, text, &message.destination.v6.sin6_addr);
	}
	*sent = send(fd, &message, sizeof(message), 0);
	*error = *sent < 0 ? errno : 0;
	struct pollfd poller = { .fd = fd, .events = POLLIN };
	if (poll(&poller, 1, 1000) != 1)
		return -1;
	memset(answer, 0, sizeof(*answer));
	return (int)recv(fd, answer, sizeof(*answer), 0);
}

int main(void)
{
	int fd = socket(PF_SYSTEM, SOCK_DGRAM, SYSPROTO_CONTROL);
	check("a kernel control socket opens", fd >= 0);
	if (fd < 0)
		return 1;
	struct ctl_info info;
	memset(&info, 0, sizeof(info));
	strcpy(info.ctl_name, "com.apple.netsrc");
	check("CTLIOCGINFO knows com.apple.netsrc", ioctl(fd, CTLIOCGINFO, &info) == 0 && info.ctl_id != 0);
	struct sockaddr_ctl address = {
		.sc_len = sizeof(address), .sc_family = AF_SYSTEM, .ss_sysaddr = AF_SYS_CONTROL, .sc_id = info.ctl_id,
	};
	check("connecting to it succeeds", connect(fd, (struct sockaddr *)&address, sizeof(address)) == 0);

	struct reply answer;
	ssize_t sent;
	int error;
	int length = ask(fd, 2, AF_INET, "127.0.0.1", &answer, &sent, &error);
	check("a version 2 request for 127.0.0.1 is answered with a version 2 reply", length == (int)sizeof(answer));
	check("the source is 127.0.0.1", answer.source.v4.sin_family == AF_INET &&
		answer.source.v4.sin_addr.s_addr == htonl(INADDR_LOOPBACK));
	check("127.0.0.1 is routeable and direct", (answer.flags & (FLAG_ROUTEABLE | FLAG_DIRECT)) == (FLAG_ROUTEABLE | FLAG_DIRECT));
	check("its interface is a loopback interface", answer.ifindex != 0);
	check("an IPv4 address has label 4 and precedence 35 (RFC 6724)",
		answer.label == 4 && answer.precedence == 35 && answer.destination_label == 4 && answer.destination_precedence == 35);

	length = ask(fd, 1, AF_INET, "127.0.0.1", &answer, &sent, &error);
	check("a version 1 request is answered with the shorter reply", length > 0 && length < (int)sizeof(answer));
	check("its source is 127.0.0.1", answer.source.v4.sin_addr.s_addr == htonl(INADDR_LOOPBACK));

	length = ask(fd, 2, AF_INET6, "::1", &answer, &sent, &error);
	check("::1 is answered", length == (int)sizeof(answer));
	check("its source is ::1", answer.source.v6.sin6_family == AF_INET6 && IN6_IS_ADDR_LOOPBACK(&answer.source.v6.sin6_addr));
	check("::1 has label 0 and precedence 50 (RFC 6724)", answer.destination_label == 0 && answer.destination_precedence == 50);

	// Requests the control does not understand get no reply; macOS also fails the send with EINVAL.
	length = ask(fd, 3, AF_INET, "127.0.0.1", &answer, &sent, &error);
	check("an unknown version gets no reply", length < 0 && (sent > 0 || error == EINVAL));
	length = ask(fd, 2, AF_UNSPEC, "", &answer, &sent, &error);
	check("a destination without a family gets no reply", length < 0 && (sent > 0 || error == EINVAL));

	close(fd);
	printf("%s\n", failures ? "FAILED" : "ALL PASSED");
	return failures != 0;
}
