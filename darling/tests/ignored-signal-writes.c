// A signal that runs no handler (here SIGUSR1, set to SIG_IGN) makes no difference to write(), writev(), send() and
// sendmsg():
// - a blocking call writes everything, although signals come while it waits for the reader,
// - a non-blocking one returns the part that fits, and does not wait or fail with EAGAIN after writing a part,
// - if the peer closes during the call, result and SIGPIPE are the same as without the signals,
// - a send timeout (SO_SNDTIMEO) is not made longer.
//
// Build: clang -o ignored-signal-writes ignored-signal-writes.c
// Run without arguments (about 15 seconds). Exits with 0 if every check passed.

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <mach/mach_time.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/uio.h>

#define BYTES (4 * 1024 * 1024)

enum call { WRITE, WRITEV, SEND, SENDMSG, CALLS };
static const char* const names[] = { "write", "writev", "send", "sendmsg" };

static char data[BYTES], received[BYTES + 1];
static int failures;
static int fds[2]; // written to: [1]
static volatile int stop, pipe_signals;

// what the helper thread does, in milliseconds from the start of the call; 0: not at all
static int signal_every_us, signal_until, read_from, close_at;
static double start;
static size_t received_bytes;

static double now_ms(void)
{
	static mach_timebase_info_data_t base;
	if (base.denom == 0)
		mach_timebase_info(&base);
	return (double) mach_absolute_time() * base.numer / base.denom / 1e6;
}

static void on_sigpipe(int sig)
{
	pipe_signals++;
}

static void* helper(void* arg)
{
	double last_signal = start;
	int closed = 0;
	sigset_t all;

	sigfillset(&all);
	pthread_sigmask(SIG_BLOCK, &all, NULL);
	while (!stop)
	{
		double now = now_ms();
		if (signal_every_us && (!signal_until || now - start < signal_until)
				&& (now - last_signal) * 1000 >= signal_every_us)
		{
			kill(getpid(), SIGUSR1);
			last_signal = now;
		}
		if (close_at && !closed && now - start >= close_at)
		{
			close(fds[0]);
			closed = 1;
		}
		if (read_from && now - start >= read_from)
		{
			ssize_t count = read(fds[0], received + received_bytes, sizeof(received) - received_bytes);
			if (count > 0)
				received_bytes += count;
			else
				usleep(100);
		}
		else
			usleep(100);
	}
	return NULL;
}

static ssize_t call(enum call which)
{
	struct iovec vector[3] = { { data, 1000 }, { data + 1000, BYTES - 3000 }, { data + BYTES - 2000, 2000 } };
	struct msghdr message = { .msg_iov = vector, .msg_iovlen = 3 };

	switch (which)
	{
		case WRITE: return write(fds[1], data, BYTES);
		case WRITEV: return writev(fds[1], vector, 3);
		case SEND: return send(fds[1], data, BYTES, 0);
		default: return sendmsg(fds[1], &message, 0);
	}
}

static void make(int is_socket)
{
	int size = 64 * 1024;

	if (!is_socket)
	{
		pipe(fds);
		return;
	}
	socketpair(AF_UNIX, SOCK_STREAM, 0, fds);
	setsockopt(fds[1], SOL_SOCKET, SO_SNDBUF, &size, sizeof(size));
}

static ssize_t timed_call(enum call which, int* error, double* ms)
{
	pthread_t thread;

	stop = pipe_signals = 0;
	received_bytes = 0;
	start = now_ms();
	pthread_create(&thread, NULL, helper, NULL);
	errno = 0;
	ssize_t result = call(which);
	*error = errno;
	*ms = now_ms() - start;
	while (read_from && result > 0 && received_bytes < result && now_ms() - start < 5000)
		usleep(1000);
	stop = 1;
	pthread_join(thread, NULL);
	if (!close_at)
		close(fds[0]);
	close(fds[1]);
	return result;
}

static void report(int ok, enum call which, int is_socket, const char* what)
{
	printf("%s: %s to a %s, %s", ok ? "ok" : "FAIL", names[which], is_socket ? "socket" : "pipe", what);
	failures += !ok;
}

static void check(enum call which, int is_socket)
{
	int error, error_before, wrong = 0;
	double ms;

	signal_every_us = 100 * 1000;
	read_from = 350;
	close_at = 0;
	make(is_socket);
	fcntl(fds[0], F_SETFL, O_NONBLOCK);
	ssize_t result = timed_call(which, &error, &ms);
	int same = received_bytes == BYTES && memcmp(data, received, BYTES) == 0;
	report(result == BYTES && same, which, is_socket, "blocking");
	printf(": %zd of %d bytes, %s\n", result, BYTES, same ? "received in order" : "not received");

	read_from = 0;
	signal_every_us = 100;
	// Signals can come faster than a process handles them; the writer then does not run until they end.
	signal_until = 50;
	for (int i = 0; i < 200; i++)
	{
		make(is_socket);
		fcntl(fds[1], F_SETFL, O_NONBLOCK);
		result = timed_call(which, &error, &ms);
		wrong += result <= 0 || result == BYTES || ms > 100;
	}
	signal_until = 0;
	report(wrong == 0, which, is_socket, "non-blocking");
	printf(": %d of 200 did not return a part at once\n", wrong);

	close_at = 250;
	signal_every_us = 0;
	make(is_socket);
	ssize_t before = timed_call(which, &error_before, &ms);
	int pipe_signals_before = pipe_signals;
	signal_every_us = 100 * 1000;
	make(is_socket);
	result = timed_call(which, &error, &ms);
	report(result == before && (result >= 0 || error == error_before) && pipe_signals == pipe_signals_before && ms > 240,
		which, is_socket, "the peer closes");
	printf(": %zd and %d SIGPIPE after %.0f ms (%zd and %d without signals)\n", result, pipe_signals, ms, before,
		pipe_signals_before);
	close_at = 0;

	if (is_socket)
	{
		struct timeval timeout = { 0, 400 * 1000 };
		make(1);
		setsockopt(fds[1], SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout));
		alarm(5); // ends the test if the timeout never does
		result = timed_call(which, &error, &ms);
		alarm(0);
		report(result > 0 && result < BYTES && ms < 600, which, is_socket, "timeout of 400 ms");
		printf(": %zd bytes after %.0f ms\n", result, ms);
	}
	fflush(stdout);
}

int main(void)
{
	for (int i = 0; i < BYTES; i++)
		data[i] = i * 7 + i / 251;
	signal(SIGUSR1, SIG_IGN);
	signal(SIGPIPE, on_sigpipe);

	check(WRITE, 0);
	check(WRITEV, 0);
	for (int which = WRITE; which < CALLS; which++)
		check(which, 1);

	printf(failures ? "%d checks FAILED\n" : "all checks passed\n", failures);
	return failures != 0;
}
