// IP_DONTFRAG and IPV6_DONTFRAG: off by default, set and cleared on datagram, ICMP (ping) and raw sockets,
// and an IPv4 datagram that does not fit is refused only while it is set.
//
//   cc ip-dontfrag.c -o ip-dontfrag && ./ip-dontfrag    (the raw sockets need root and are skipped without it)
#define __APPLE_USE_RFC_3542 // IPV6_DONTFRAG
#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

static int failures;
#define CHECK(cond, what) do { if (!(cond)) { failures++; printf("FAIL %s: %s (errno %d)\n", name, what, errno); } } while (0)

static int get(int fd, int level, int option)
{
	int value = -1;
	socklen_t length = sizeof(value);
	return getsockopt(fd, level, option, &value, &length) == 0 && length == sizeof(value) ? value : -1;
}

static void test(const char* name, int family, int type, int protocol, int level, int option)
{
	const int fd = socket(family, type, protocol);
	if (fd < 0 && (errno == EPERM || errno == EACCES)) {
		printf("SKIP %s: not permitted\n", name);
		return;
	}
	CHECK(fd >= 0, "socket");
	if (fd < 0)
		return;

	int on = 1, off = 0;
	CHECK(get(fd, level, option) == 0, "off by default");
	CHECK(setsockopt(fd, level, option, &on, sizeof(on)) == 0, "set");
	CHECK(get(fd, level, option) == 1, "reads as set");
	CHECK(setsockopt(fd, level, option, &off, sizeof(off)) == 0, "clear");
	CHECK(get(fd, level, option) == 0, "reads as cleared");
	errno = 0;
	CHECK(setsockopt(fd, level, option, &on, 1) == -1 && errno == EINVAL, "a short value is EINVAL");
	const int two[2] = { 1, 1 };
	errno = 0;
	if (level == IPPROTO_IPV6)
		CHECK(setsockopt(fd, level, option, two, sizeof(two)) == -1 && errno == EINVAL, "a long value is EINVAL");
	else
		CHECK(setsockopt(fd, level, option, two, sizeof(two)) == 0, "a long value is accepted");
	errno = 0;
	CHECK(setsockopt(fd, level, option, NULL, sizeof(on)) == -1 && errno == EFAULT, "NULL is EFAULT");
	close(fd);
}

// 192.0.2.1 is reserved for documentation (RFC 5737)
static void test_send(void)
{
	const char* name = "send";
	static char data[9000];
	struct sockaddr_in to = { .sin_family = AF_INET, .sin_port = htons(9) };
	inet_pton(AF_INET, "192.0.2.1", &to.sin_addr);
	const int fd = socket(AF_INET, SOCK_DGRAM, 0), on = 1, off = 0;

	if (sendto(fd, data, sizeof(data), 0, (struct sockaddr*)&to, sizeof(to)) < 0) {
		printf("SKIP %s: no route (errno %d)\n", name, errno);
		close(fd);
		return;
	}
	CHECK(setsockopt(fd, IPPROTO_IP, IP_DONTFRAG, &on, sizeof(on)) == 0, "set");
	errno = 0;
	CHECK(sendto(fd, data, sizeof(data), 0, (struct sockaddr*)&to, sizeof(to)) == -1 && errno == EMSGSIZE,
		"9000 bytes are EMSGSIZE while set (needs an MTU below 9000)");
	CHECK(setsockopt(fd, IPPROTO_IP, IP_DONTFRAG, &off, sizeof(off)) == 0, "clear");
	CHECK(sendto(fd, data, sizeof(data), 0, (struct sockaddr*)&to, sizeof(to)) == sizeof(data), "sent once cleared");
	close(fd);
}

int main(void)
{
	test_send();
	test("udp4", AF_INET, SOCK_DGRAM, 0, IPPROTO_IP, IP_DONTFRAG);
	test("icmp4", AF_INET, SOCK_DGRAM, IPPROTO_ICMP, IPPROTO_IP, IP_DONTFRAG);
	test("raw4", AF_INET, SOCK_RAW, IPPROTO_ICMP, IPPROTO_IP, IP_DONTFRAG);
	test("udp6", AF_INET6, SOCK_DGRAM, 0, IPPROTO_IPV6, IPV6_DONTFRAG);
	test("icmp6", AF_INET6, SOCK_DGRAM, IPPROTO_ICMPV6, IPPROTO_IPV6, IPV6_DONTFRAG);
	test("raw6", AF_INET6, SOCK_RAW, IPPROTO_ICMPV6, IPPROTO_IPV6, IPV6_DONTFRAG);
	puts(failures ? "FAIL" : "PASS");
	return failures != 0;
}
