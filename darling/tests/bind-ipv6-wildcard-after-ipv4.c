// Copyright (C) 2026 Lubos Dolezel
//
// Binding the IPv6 wildcard [::] and the IPv4 wildcard 0.0.0.0 to the same port.
//
// Observed on macOS 26.7.3 and 10.14.4 (x86_64, i386 alike):
//  - [::]:P (IPV6_V6ONLY left at its default, 0) succeeds after 0.0.0.0:P and getsockopt(IPV6_V6ONLY) still
//    answers 0 for it; each socket then receives only its own family's connections;
//  - 0.0.0.0:P after a dual-stack [::]:P is EADDRINUSE, and so is a second [::]:P (with or without
//    IPV6_V6ONLY);
//  - 0.0.0.0:P after an IPV6_V6ONLY [::]:P succeeds.
// Linux (Darling's host) refuses the first case, so bind() retries it IPv6-only and hides that from getsockopt.
#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <stdio.h>
#include <string.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>

static int failures;
#define CHECK(cond, ...) do { if (!(cond)) { failures++; printf("FAIL: " __VA_ARGS__); printf("\n"); } } while (0)

static int bind4(int port, int *err)
{
	int fd = socket(AF_INET, SOCK_STREAM, 0);
	struct sockaddr_in a;
	memset(&a, 0, sizeof(a));
	a.sin_len = sizeof(a);
	a.sin_family = AF_INET;
	a.sin_port = htons(port);
	if (bind(fd, (struct sockaddr *)&a, sizeof(a)) != 0) {
		*err = errno;
		close(fd);
		return -1;
	}
	*err = 0;
	return fd;
}

// v6only: -1 leaves the default
static int bind6(int port, int v6only, int *err)
{
	int fd = socket(AF_INET6, SOCK_STREAM, 0);
	struct sockaddr_in6 a;
	memset(&a, 0, sizeof(a));
	a.sin6_len = sizeof(a);
	a.sin6_family = AF_INET6;
	a.sin6_port = htons(port);
	if (v6only >= 0)
		setsockopt(fd, IPPROTO_IPV6, IPV6_V6ONLY, &v6only, sizeof(v6only));
	if (bind(fd, (struct sockaddr *)&a, sizeof(a)) != 0) {
		*err = errno;
		close(fd);
		return -1;
	}
	*err = 0;
	return fd;
}

static int v6only_of(int fd)
{
	int v = -7;
	socklen_t l = sizeof(v);
	getsockopt(fd, IPPROTO_IPV6, IPV6_V6ONLY, &v, &l);
	return v;
}

static int ready(int fd)
{
	fd_set s;
	struct timeval tv = { 2, 0 };
	FD_ZERO(&s);
	FD_SET(fd, &s);
	return select(fd + 1, &s, NULL, NULL, &tv) == 1;
}

int main(void)
{
	setvbuf(stdout, NULL, _IOLBF, 0);
	int base = 30000 + (getpid() % 20000);
	int e4, e6, a, b;

	// [::] after 0.0.0.0
	a = bind4(base, &e4);
	b = bind6(base, -1, &e6);
	CHECK(a >= 0, "bind 0.0.0.0:%d: errno %d", base, e4);
	CHECK(b >= 0, "bind [::]:%d after 0.0.0.0:%d: errno %d (want success)", base, base, e6);
	if (b >= 0)
		CHECK(v6only_of(b) == 0, "getsockopt(IPV6_V6ONLY) of that socket is %d, want 0", v6only_of(b));
	if (a >= 0 && b >= 0) {
		// each socket gets the connections of its own family
		listen(a, 4);
		listen(b, 4);
		int c4 = socket(AF_INET, SOCK_STREAM, 0);
		struct sockaddr_in d4;
		memset(&d4, 0, sizeof(d4));
		d4.sin_len = sizeof(d4);
		d4.sin_family = AF_INET;
		d4.sin_port = htons(base);
		d4.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
		CHECK(connect(c4, (struct sockaddr *)&d4, sizeof(d4)) == 0, "connect to 127.0.0.1:%d: errno %d", base, errno);
		CHECK(ready(a), "the IPv4 socket did not receive the IPv4 connection");
		CHECK(!(ready(b)), "the IPv6 socket received an IPv4 connection");
		close(c4);
		int c6 = socket(AF_INET6, SOCK_STREAM, 0);
		struct sockaddr_in6 d6;
		memset(&d6, 0, sizeof(d6));
		d6.sin6_len = sizeof(d6);
		d6.sin6_family = AF_INET6;
		d6.sin6_port = htons(base);
		d6.sin6_addr = in6addr_loopback;
		if (connect(c6, (struct sockaddr *)&d6, sizeof(d6)) == 0)
			CHECK(ready(b), "the IPv6 socket did not receive the IPv6 connection");
		else
			printf("note: no IPv6 loopback here (errno %d), connection check skipped\n", errno);
		close(c6);
	}
	if (a >= 0) close(a);
	if (b >= 0) close(b);

	// 0.0.0.0 after a dual-stack [::]
	base++;
	b = bind6(base, -1, &e6);
	a = bind4(base, &e4);
	CHECK(b >= 0, "bind [::]:%d: errno %d", base, e6);
	CHECK(a < 0 && e4 == EADDRINUSE, "bind 0.0.0.0:%d after a dual-stack [::]:%d: %s (errno %d), want EADDRINUSE", base, base, a < 0 ? "failed" : "succeeded", e4);
	if (a >= 0) close(a);
	if (b >= 0) close(b);

	// 0.0.0.0 after an IPv6-only [::]
	base++;
	b = bind6(base, 1, &e6);
	a = bind4(base, &e4);
	CHECK(b >= 0 && v6only_of(b) == 1, "bind IPv6-only [::]:%d: errno %d", base, e6);
	CHECK(a >= 0, "bind 0.0.0.0:%d after IPv6-only [::]:%d: errno %d", base, base, e4);
	if (a >= 0) close(a);
	if (b >= 0) close(b);

	// a real IPv6 clash stays EADDRINUSE, with and without IPV6_V6ONLY
	for (int v = -1; v <= 1; v += 2) {
		base++;
		int first = bind6(base, v, &e6);
		int second = bind6(base, v, &e6);
		CHECK(first >= 0, "first [::]:%d: errno %d", base, e6);
		CHECK(second < 0 && e6 == EADDRINUSE, "second [::]:%d (v6only %d): %s, errno %d, want EADDRINUSE", base, v, second < 0 ? "failed" : "succeeded", e6);
		if (first >= 0) close(first);
		if (second >= 0) close(second);
	}

	printf(failures ? "FAILED\n" : "PASS\n");
	return failures ? 1 : 0;
}
