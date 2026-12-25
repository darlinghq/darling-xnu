// SO_NREAD and SO_NWRITE (<sys/socket.h>): the bytes waiting to be read from a socket, and the bytes written to it
// that are still in its send buffer. For a datagram socket SO_NREAD is the size of the first datagram. See
// so-nread.md.
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

static int failures;

static void check(int condition, const char* what)
{
	if (!condition) {
		printf("FAIL: %s\n", what);
		failures++;
	}
}

static int option(int fd, int name)
{
	int value = -1;
	socklen_t length = sizeof value;
	if (getsockopt(fd, SOL_SOCKET, name, &value, &length) < 0)
		return -1000 - errno;
	return value;
}

static int wait_nread(int fd, int want)
{
	int value = -1;
	for (int i = 0; i < 200 && (value = option(fd, SO_NREAD)) != want; i++)
		usleep(10000);
	return value;
}

int main(void)
{
	struct sockaddr_in address = { .sin_len = sizeof address, .sin_family = AF_INET };
	address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	socklen_t length = sizeof address;

	// TCP
	int server = socket(AF_INET, SOCK_STREAM, 0);
	check(bind(server, (struct sockaddr*)&address, length) == 0 && listen(server, 1) == 0 &&
		getsockname(server, (struct sockaddr*)&address, &length) == 0, "TCP listener");
	int client = socket(AF_INET, SOCK_STREAM, 0);
	check(connect(client, (struct sockaddr*)&address, length) == 0, "connect");
	int peer = accept(server, NULL, NULL);
	check(peer >= 0, "accept");
	check(option(peer, SO_NREAD) == 0, "TCP: SO_NREAD is 0 with nothing sent");
	check(option(client, SO_NWRITE) == 0, "TCP: SO_NWRITE is 0 with nothing unsent");
	check(write(client, "hello", 5) == 5 && write(client, "world!", 6) == 6, "TCP: write");
	check(wait_nread(peer, 11) == 11, "TCP: SO_NREAD counts all bytes written");
	char buffer[16];
	check(read(peer, buffer, 4) == 4, "TCP: read part");
	check(option(peer, SO_NREAD) == 7, "TCP: SO_NREAD counts what is left");
	close(client);
	close(peer);
	close(server);

	// UDP
	struct sockaddr_in udp_address = { .sin_len = sizeof udp_address, .sin_family = AF_INET };
	udp_address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	length = sizeof udp_address;
	int receiver = socket(AF_INET, SOCK_DGRAM, 0);
	check(bind(receiver, (struct sockaddr*)&udp_address, length) == 0 &&
		getsockname(receiver, (struct sockaddr*)&udp_address, &length) == 0, "UDP socket");
	int sender = socket(AF_INET, SOCK_DGRAM, 0);
	check(option(receiver, SO_NREAD) == 0, "UDP: SO_NREAD is 0 with nothing sent");
	sendto(sender, "abc", 3, 0, (struct sockaddr*)&udp_address, length);
	sendto(sender, "defghij", 7, 0, (struct sockaddr*)&udp_address, length);
	usleep(100000);
	check(option(receiver, SO_NREAD) == 3, "UDP: SO_NREAD is the size of the first datagram");
	close(sender);
	close(receiver);

	// Not a socket
	int fd = open("/dev/null", O_RDONLY);
	check(option(fd, SO_NREAD) == -1000 - ENOTSOCK, "/dev/null: ENOTSOCK");
	close(fd);

	if (failures) {
		printf("%d failure(s)\n", failures);
		return 1;
	}
	printf("PASS\n");
	return 0;
}
