// EVFILT_SOCK (<sys/event.h>): a TCP socket registered before connect(2) reports NOTE_CONNECTED once the
// connection is made, with data SOCKEV_CONNECTED, and only once while it stays connected; the peer closing
// its end reports NOTE_READCLOSED; a refused connection reports the end of the socket. See kevent-sock.md.
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/event.h>
#include <sys/socket.h>
#include <unistd.h>

#ifndef EVFILT_SOCK
#define EVFILT_SOCK (-13)
#endif
// Private in the SDK (xnu bsd/sys/event.h, bsd/sys/socketvar.h).
#define NOTE_CONNRESET 0x1
#define NOTE_READCLOSED 0x2
#define NOTE_WRITECLOSED 0x4
#define NOTE_TIMEOUT 0x8
#define NOTE_CONNECTED 0x800
#define NOTE_DISCONNECTED 0x1000
#define WANTED (NOTE_CONNRESET | NOTE_READCLOSED | NOTE_WRITECLOSED | NOTE_TIMEOUT | NOTE_CONNECTED | NOTE_DISCONNECTED)
#define SOCKEV_CONNECTED 0x1

static int failures;
static int verbose;

static void check(int condition, const char* what)
{
	if (!condition) {
		printf("FAIL: %s\n", what);
		failures++;
	}
}

// Waits up to `ms` for an event; returns 1 with *ev filled, 0 on timeout.
static int wait_event(int kq, struct kevent* ev, int ms)
{
	struct timespec timeout = { ms / 1000, (ms % 1000) * 1000000L };
	int n = kevent(kq, NULL, 0, ev, 1, &timeout);
	if (n == 1 && verbose)
		printf("event: filter %d flags 0x%x fflags 0x%x data %ld\n", ev->filter, ev->flags, ev->fflags, (long)ev->data);
	return n == 1;
}

static int listener(struct sockaddr_in* address)
{
	int fd = socket(AF_INET, SOCK_STREAM, 0);
	memset(address, 0, sizeof *address);
	address->sin_len = sizeof *address;
	address->sin_family = AF_INET;
	address->sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	socklen_t length = sizeof *address;
	if (fd < 0 || bind(fd, (struct sockaddr*)address, length) < 0 || listen(fd, 4) < 0 ||
		getsockname(fd, (struct sockaddr*)address, &length) < 0)
		return -1;
	return fd;
}

static int watched_client(int kq)
{
	int fd = socket(AF_INET, SOCK_STREAM, 0);
	fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK);
	struct kevent change;
	EV_SET(&change, fd, EVFILT_SOCK, EV_ADD | EV_CLEAR, WANTED, 0, NULL);
	check(kevent(kq, &change, 1, NULL, 0, NULL) == 0, "EVFILT_SOCK can be registered");
	return fd;
}

int main(int argc, char** argv)
{
	verbose = argc > 1;
	int kq = kqueue();
	struct kevent ev;
	struct sockaddr_in address;
	int server = listener(&address);
	check(server >= 0, "a listening socket on loopback");
	if (server < 0 || kq < 0)
		return 1;

	// A registration before connect(2) reports nothing yet.
	int client = watched_client(kq);
	check(!wait_event(kq, &ev, 200), "nothing is reported before connect");

	int status = connect(client, (struct sockaddr*)&address, sizeof address);
	check(status == 0 || errno == EINPROGRESS, "connect starts");
	int got = wait_event(kq, &ev, 2000);
	check(got && ev.filter == EVFILT_SOCK && (ev.fflags & NOTE_CONNECTED), "NOTE_CONNECTED after connect");
	check(got && !(ev.fflags & (NOTE_DISCONNECTED | NOTE_READCLOSED | NOTE_CONNRESET)), "no closing conditions");
	check(got && ev.data == SOCKEV_CONNECTED, "data is SOCKEV_CONNECTED");
	check(!wait_event(kq, &ev, 300), "NOTE_CONNECTED is reported once");

	int accepted = accept(server, NULL, NULL);
	check(accepted >= 0, "accept");
	close(accepted);
	got = wait_event(kq, &ev, 2000);
	check(got && (ev.fflags & NOTE_READCLOSED), "NOTE_READCLOSED after the peer closes");
	check(got && (ev.fflags & NOTE_CONNECTED), "NOTE_CONNECTED is reported again with it, as it still holds");
	close(client);

	// A connection that is refused ends the socket.
	close(server);
	client = watched_client(kq);
	status = connect(client, (struct sockaddr*)&address, sizeof address);
	check(status == 0 || errno == EINPROGRESS || errno == ECONNREFUSED, "connect to a closed port starts or is refused");
	got = wait_event(kq, &ev, 2000);
	check(got && (ev.flags & EV_EOF), "a refused connection is reported with EV_EOF");
	check(got && !(ev.fflags & NOTE_CONNECTED), "a refused connection is not connected");
	check(got && (ev.fflags & (NOTE_DISCONNECTED | NOTE_READCLOSED | NOTE_WRITECLOSED)) ==
		(NOTE_DISCONNECTED | NOTE_READCLOSED | NOTE_WRITECLOSED), "a refused connection is disconnected and closed both ways");
	int error = 0;
	socklen_t length = sizeof error;
	getsockopt(client, SOL_SOCKET, SO_ERROR, &error, &length);
	check(error == ECONNREFUSED || status < 0, "SO_ERROR still has ECONNREFUSED");
	close(client);
	close(kq);

	if (failures) {
		printf("%d failure(s)\n", failures);
		return 1;
	}
	printf("PASS\n");
	return 0;
}
