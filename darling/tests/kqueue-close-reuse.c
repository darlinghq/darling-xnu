// Descriptor numbers freed by close() and dup2() must not take a later registration of that number
// with them.
//
// A kqueue registration is keyed by the descriptor number. When close() releases the number before
// the kqueue forgets it, another thread's socket() can receive the number, register it, and then
// lose that registration to the late cleanup. dup2() closes its target the same way.
//
// Cases (each prints one line, exit status is 1 if any lost an event):
//  closers: 3 threads loop close(socket()) while the main thread creates a listener, registers
//           EVFILT_READ, connects to it and waits for the event.
//  dup2:    a listener registered on fd N is replaced by dup2(other_listener, N); a connection to
//           the new socket must be reported against N.
//  dup2-bad-source: dup2() from a closed descriptor fails with EBADF and leaves the registration of
//           the target alone.
//  dup2-same: dup2(fd, fd) leaves the registration alone.
//  kqueue:  closing a watched kqueue removes the registration (EV_DELETE fails with ENOENT), and a
//           listener that gets the number can be registered with a kqueue that watched it.
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <sys/event.h>
#include <sys/socket.h>
#include <unistd.h>

#define CLOSER_ITERATIONS 500
#define CLOSERS 3
#define EVENT_WAIT_MS 300

static volatile int stop;

static void *closer(void *arg)
{
	while (!stop)
		close(socket(AF_INET, SOCK_STREAM, 0));
	return NULL;
}

static int listener_on_loopback(struct sockaddr_in *addr)
{
	socklen_t len = sizeof(*addr);
	int fd = socket(AF_INET, SOCK_STREAM, 0);

	memset(addr, 0, sizeof(*addr));
	addr->sin_len = sizeof(*addr);
	addr->sin_family = AF_INET;
	addr->sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	if (fd < 0 || bind(fd, (struct sockaddr *)addr, sizeof(*addr)) != 0 || listen(fd, 16) != 0 ||
	    getsockname(fd, (struct sockaddr *)addr, &len) != 0) {
		perror("listener");
		_exit(2);
	}
	return fd;
}

static void watch(int kq, int fd)
{
	struct kevent change;

	EV_SET(&change, fd, EVFILT_READ, EV_ADD | EV_ENABLE | EV_CLEAR, 0, 0, NULL);
	if (kevent(kq, &change, 1, NULL, 0, NULL) != 0) {
		perror("kevent EV_ADD");
		_exit(2);
	}
}

// Connects to addr and returns 1 when kqueue reports the listener 'fd' readable.
static int connection_reported(int kq, int fd, const struct sockaddr_in *addr)
{
	struct kevent event;
	struct timespec timeout = { 0, EVENT_WAIT_MS * 1000000L };
	int client = socket(AF_INET, SOCK_STREAM, 0);
	int n;

	connect(client, (const struct sockaddr *)addr, sizeof(*addr));
	n = kevent(kq, NULL, 0, &event, 1, &timeout);
	close(client);
	return n == 1 && event.ident == (uintptr_t)fd && event.filter == EVFILT_READ;
}

static int test_closers(int kq)
{
	pthread_t threads[CLOSERS];
	int lost = 0;

	for (int i = 0; i < CLOSERS; i++)
		pthread_create(&threads[i], NULL, closer, NULL);

	for (int i = 0; i < CLOSER_ITERATIONS; i++) {
		struct sockaddr_in addr;
		int listener = listener_on_loopback(&addr);

		watch(kq, listener);
		if (!connection_reported(kq, listener, &addr))
			lost++;
		close(listener);
	}

	stop = 1;
	for (int i = 0; i < CLOSERS; i++)
		pthread_join(threads[i], NULL);

	printf("closers: lost %d of %d\n", lost, CLOSER_ITERATIONS);
	return lost;
}

static int test_dup2(int kq)
{
	struct sockaddr_in addr_a, addr_b;
	int a = listener_on_loopback(&addr_a);
	int b = listener_on_loopback(&addr_b);
	int lost = 0;

	watch(kq, a);
	if (dup2(b, a) != a) {
		perror("dup2");
		_exit(2);
	}
	close(b);
	watch(kq, a);
	if (!connection_reported(kq, a, &addr_b))
		lost = 1;
	close(a);
	printf("dup2: lost %d of 1\n", lost);
	return lost;
}

static int test_dup2_bad_source(int kq)
{
	struct sockaddr_in addr;
	int l = listener_on_loopback(&addr);
	int lost = 0;

	// libkqueue duplicates each registered descriptor into the lowest free number, so the closed number must be far away
	int unused = fcntl(0, F_DUPFD, 200);

	close(unused);
	watch(kq, l);
	int r = dup2(unused, l);

	if (r != -1 || errno != EBADF) {
		printf("dup2-bad-source: dup2 returned %d, errno %d (want -1, %d)\n", r, errno, EBADF);
		lost = 1;
	}
	if (!connection_reported(kq, l, &addr)) {
		printf("dup2-bad-source: registration of fd %d lost\n", l);
		lost = 1;
	}
	close(l);
	printf("dup2-bad-source: lost %d of 1\n", lost);
	return lost;
}

static int test_dup2_same(int kq)
{
	struct sockaddr_in addr;
	int l = listener_on_loopback(&addr);
	int lost = 0;

	watch(kq, l);
	if (dup2(l, l) != l)
		lost = 1;
	if (!connection_reported(kq, l, &addr))
		lost = 1;
	close(l);
	printf("dup2-same: lost %d of 1\n", lost);
	return lost;
}

static int test_closed_kqueue(int kq)
{
	struct sockaddr_in addr;
	struct kevent change;
	int other = kqueue();
	int inner = kqueue();
	int lost = 0;

	watch(kq, inner);
	watch(other, inner);
	close(inner);

	EV_SET(&change, inner, EVFILT_READ, EV_DELETE, 0, 0, NULL);
	if (kevent(kq, &change, 1, NULL, 0, NULL) != -1 || errno != ENOENT) {
		printf("kqueue: registration of closed kqueue %d is left\n", inner);
		lost = 1;
	}
	// no EV_DELETE on 'other', and F_DUPFD rather than dup2(): both would drop a stale registration
	int l = listener_on_loopback(&addr);
	if (l != inner) {
		if (fcntl(l, F_DUPFD, inner) != inner) {
			perror("fcntl F_DUPFD");
			_exit(2);
		}
		close(l);
	}
	watch(other, inner);
	if (!connection_reported(other, inner, &addr))
		lost = 1;
	close(inner);
	close(other);
	printf("kqueue: lost %d of 1\n", lost);
	return lost;
}

int main(void)
{
	int kq = kqueue();
	int lost = 0;

	if (kq < 0) {
		perror("kqueue");
		return 2;
	}
	lost += test_dup2(kq);
	lost += test_dup2_bad_source(kq);
	lost += test_dup2_same(kq);
	lost += test_closed_kqueue(kq);
	lost += test_closers(kq);
	close(kq);
	printf(lost ? "FAIL\n" : "PASS\n");
	return lost != 0;
}
