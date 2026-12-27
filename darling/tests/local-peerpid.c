// LOCAL_PEERPID and LOCAL_PEEREPID (<sys/un.h>, level SOL_LOCAL): the process ID of the peer of a local socket.
#include <errno.h>
#include <netinet/in.h>
#include <netinet/ip.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

static int failures;

static void check(int condition, const char* what)
{
	if (!condition) {
		printf("FAIL: %s\n", what);
		failures++;
	}
}

// the pid, or -errno; both options have to agree
static int peer(int fd)
{
	int result[2];
	for (int i = 0; i < 2; i++) {
		pid_t pid = -1000;
		socklen_t length = sizeof pid;
		int name = i ? LOCAL_PEEREPID : LOCAL_PEERPID;
		result[i] = getsockopt(fd, SOL_LOCAL, name, &pid, &length) < 0 ? -errno : pid;
		if (result[i] >= 0 && length != sizeof pid)
			result[i] = -1001;
	}
	return result[0] == result[1] ? result[0] : -1002;
}

static void signal_other(int fd) { write(fd, "x", 1); }
static void wait_other(int fd) { char c; read(fd, &c, 1); }

static void pass_descriptor(int via, int fd)
{
	char data = 'x';
	struct iovec iov = { &data, 1 };
	union { struct cmsghdr header; char space[CMSG_SPACE(sizeof(int))]; } control = { { 0 } };
	struct msghdr message = { .msg_iov = &iov, .msg_iovlen = 1, .msg_control = &control, .msg_controllen = CMSG_LEN(sizeof(int)) };
	control.header.cmsg_len = CMSG_LEN(sizeof(int));
	control.header.cmsg_level = SOL_SOCKET;
	control.header.cmsg_type = SCM_RIGHTS;
	memcpy(CMSG_DATA(&control.header), &fd, sizeof fd);
	check(sendmsg(via, &message, 0) == 1, "sendmsg with a descriptor");
}

int main(void)
{
	int pair[2], to_child[2], to_parent[2];
	pid_t self = getpid();

	// no peer
	int stream = socket(AF_UNIX, SOCK_STREAM, 0), datagram = socket(AF_UNIX, SOCK_DGRAM, 0);
	check(peer(stream) == -ENOTCONN, "unconnected stream socket: ENOTCONN");
	check(peer(datagram) == -ENOTCONN, "unconnected datagram socket: ENOTCONN");
	close(datagram);
	check(pipe(to_child) == 0 && pipe(to_parent) == 0, "pipe");
	check(peer(to_child[0]) == -ENOTSOCK, "pipe: ENOTSOCK");
	check(peer(-1) == -EBADF, "bad descriptor: EBADF");

	// socketpair()
	for (int i = 0; i < 2; i++) {
		check(socketpair(AF_UNIX, i ? SOCK_DGRAM : SOCK_STREAM, 0, pair) == 0, "socketpair");
		check(peer(pair[0]) == self && peer(pair[1]) == self, i ? "datagram pair: own pid" : "stream pair: own pid");
		close(pair[1]);
		if (!i)
			check(peer(pair[0]) == -ENOTCONN, "peer closed: ENOTCONN");
		close(pair[0]);
	}
	socketpair(AF_UNIX, SOCK_STREAM, 0, pair);
	shutdown(pair[0], SHUT_WR);
	check(peer(pair[0]) == self && peer(pair[1]) == self, "one direction shut down: still the peer's pid");
	close(pair[0]);
	close(pair[1]);

	// lengths
	socketpair(AF_UNIX, SOCK_STREAM, 0, pair);
	for (int length = -1; length <= 8; length++) {
		unsigned char value[8];
		int expected = (length < 0 || length > 4) ? 4 : length, got = length;
		memset(value, 0xAA, sizeof value);
		int result = getsockopt(pair[0], SOL_LOCAL, LOCAL_PEERPID, value, (socklen_t*)&got);
		check(result == 0 && got == expected && memcmp(value, &self, expected) == 0 && value[expected == 4 ? 4 : expected] == 0xAA,
			"a buffer of another size gets the leading bytes, and the length says how many");
	}
	pid_t pid;
	socklen_t length = sizeof pid;
	check(getsockopt(pair[0], SOL_LOCAL, LOCAL_PEERPID, NULL, &length) == 0 && length == 0, "no buffer: length 0");
	check(getsockopt(pair[0], SOL_LOCAL, LOCAL_PEERPID, &pid, NULL) == -1 && errno == EFAULT, "no length: EFAULT");
	check(getsockopt(stream, SOL_LOCAL, LOCAL_PEERPID, &pid, NULL) == -1 && errno == EFAULT, "unconnected, no length: EFAULT");
	close(pair[0]);
	close(pair[1]);

	// two processes
	struct sockaddr_un address = { .sun_family = AF_UNIX };
	snprintf(address.sun_path, sizeof address.sun_path, "%s/peerpid.%d", getenv("TMPDIR") ? getenv("TMPDIR") : "/tmp", self);
	unlink(address.sun_path);
	check(bind(stream, (struct sockaddr*)&address, sizeof address) == 0, "bind");
	check(peer(stream) == -ENOTCONN, "bound socket: ENOTCONN");
	check(listen(stream, 5) == 0, "listen");
	check(peer(stream) == -ENOTCONN, "listening socket: ENOTCONN");
	fflush(stdout);
	pid_t child = fork();
	if (child == 0) {
		failures = 0;
		int client = socket(AF_UNIX, SOCK_STREAM, 0);
		check(connect(client, (struct sockaddr*)&address, sizeof address) == 0, "connect");
		check(peer(client) == self, "connected, not accepted yet: the listener's pid");
		signal_other(to_parent[1]);
		wait_other(to_child[0]);
		check(peer(client) == self, "connected: the server's pid");
		fflush(stdout);
		_exit(failures != 0);
	}
	wait_other(to_parent[0]);
	int server = accept(stream, NULL, NULL);
	check(peer(server) == child, "accepted: the client's pid");
	check(peer(stream) == -ENOTCONN, "listening socket with a connection: ENOTCONN");
	signal_other(to_child[1]);
	int status = -1;
	waitpid(child, &status, 0);
	check(status == 0, "checks in the client");
	check(peer(server) == -ENOTCONN, "peer exited: ENOTCONN");
	close(server);

	// the peer's end in another process that has not used it
	socketpair(AF_UNIX, SOCK_STREAM, 0, pair);
	child = fork();
	if (child == 0) {
		char data;
		struct iovec iov = { &data, 1 };
		char control[CMSG_SPACE(sizeof(int))];
		struct msghdr message = { .msg_iov = &iov, .msg_iovlen = 1, .msg_control = control, .msg_controllen = sizeof control };
		close(pair[0]);
		recvmsg(pair[1], &message, 0);
		signal_other(to_parent[1]);
		wait_other(to_child[0]);
		_exit(0);
	}
	close(pair[1]);
	int client = socket(AF_UNIX, SOCK_STREAM, 0);
	connect(client, (struct sockaddr*)&address, sizeof address);
	server = accept(stream, NULL, NULL);
	pass_descriptor(pair[0], client);
	close(client);
	wait_other(to_parent[0]);
	check(peer(server) == self, "peer's end passed on, not used: the pid of the process that connected");
	signal_other(to_child[1]);
	waitpid(child, NULL, 0);
	check(peer(server) == -ENOTCONN, "peer's end passed on, that process exited: ENOTCONN");
	close(server);
	close(stream);
	unlink(address.sun_path);

	// IP_TOS and IP_HDRINCL have the same level and numbers
	int inet = socket(AF_INET, SOCK_DGRAM, 0), tos = IPTOS_LOWDELAY, value = -1;
	length = sizeof value;
	check(setsockopt(inet, IPPROTO_IP, IP_TOS, &tos, sizeof tos) == 0 &&
		getsockopt(inet, IPPROTO_IP, IP_TOS, &value, &length) == 0 && value == tos, "IP_TOS of an AF_INET socket");
	close(inet);

	if (failures) {
		printf("%d failure(s)\n", failures);
		return 1;
	}
	printf("PASS\n");
	return 0;
}
