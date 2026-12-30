// A signal that runs no handler (SIG_IGN, or a default action that ignores it) is not visible to a blocking call:
// the call does not fail with EINTR and does not start its timeout again.
// Checked for an ignored SIGUSR1 and for SIGCHLD with its default action, the latter also while a kqueue filter
// counts it. Three signals arrive during each call.
//
// Build: clang -o ignored-signal-calls ignored-signal-calls.c
// Run without arguments (about 35 seconds), or with 0, 1 or 2 for one of the three. Exits with 0 if every check passed.

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <semaphore.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <mach/mach.h>
#include <mach/mach_time.h>
#include <sys/event.h>
#include <sys/select.h>
#include <sys/wait.h>

// The variants that are no cancellation points.
#ifndef __LP64__
#define NOCANCEL "$NOCANCEL$UNIX2003"
#else
#define NOCANCEL "$NOCANCEL"
#endif
int poll_nocancel(struct pollfd*, nfds_t, int) __asm("_poll" NOCANCEL);
int select_nocancel(int, fd_set*, fd_set*, fd_set*, struct timeval*) __asm("_select" NOCANCEL);

#define CALL_MS 600 // the timeout of a call, or when what it waits for happens

enum what { SIGUSR1_IGNORED, SIGCHLD_DEFAULT, SIGCHLD_FILTER };
enum event { NONE, BYTE, POST, USR2 };

static int failures;
static enum what what;
static enum event event;
static double start;
static int fds[2];
static sem_t* sem;
static semaphore_t mach_sem;

static double now_ms(void)
{
	static mach_timebase_info_data_t base;
	if (base.denom == 0)
		mach_timebase_info(&base);
	return (double) mach_absolute_time() * base.numer / base.denom / 1e6;
}

static void wait_until(double ms)
{
	while (now_ms() < start + ms)
		usleep(1000);
}

static void handler(int sig)
{
}

static void* helper(void* arg)
{
	sigset_t all;
	sigfillset(&all);
	pthread_sigmask(SIG_BLOCK, &all, NULL);

	for (int i = 1; i <= 3; i++)
	{
		wait_until(CALL_MS / 4 * i);
		if (what == SIGUSR1_IGNORED)
			kill(getpid(), SIGUSR1);
	}
	wait_until(CALL_MS);
	switch (event)
	{
		case NONE: break;
		case BYTE: write(fds[1], "x", 1); break;
		case POST: sem_post(sem); break;
		case USR2: kill(getpid(), SIGUSR2); break;
	}
	return NULL;
}

static int poll_with(int (*function)(struct pollfd*, nfds_t, int))
{
	struct pollfd fd = { fds[0], POLLIN };
	return function(&fd, 1, CALL_MS) == 0;
}

static int select_with(int (*function)(int, fd_set*, fd_set*, fd_set*, struct timeval*))
{
	struct timeval timeout = { 0, CALL_MS * 1000 };
	fd_set set;
	FD_ZERO(&set);
	FD_SET(fds[0], &set);
	return function(fds[0] + 1, &set, NULL, NULL, &timeout) == 0;
}

static int call_poll(void) { return poll_with(poll); }
static int call_poll_nocancel(void) { return poll_with(poll_nocancel); }

static int call_poll_forever(void)
{
	struct pollfd fd = { fds[0], POLLIN };
	return poll_nocancel(&fd, 1, -1) == 1;
}

static int call_select(void) { return select_with(select); }
static int call_select_nocancel(void) { return select_with(select_nocancel); }

static int call_nanosleep(void)
{
	struct timespec time = { 0, CALL_MS * 1000000 };
	return nanosleep(&time, NULL) == 0;
}

static int call_cond_wait(void)
{
	static pthread_mutex_t mutex = PTHREAD_MUTEX_INITIALIZER;
	static pthread_cond_t cond = PTHREAD_COND_INITIALIZER;
	struct timespec time = { 0, CALL_MS * 1000000 };
	pthread_mutex_lock(&mutex);
	int result = pthread_cond_timedwait_relative_np(&cond, &mutex, &time);
	pthread_mutex_unlock(&mutex);
	return result == ETIMEDOUT;
}

static int call_semaphore_wait(void)
{
	mach_timespec_t time = { 0, CALL_MS * 1000000 };
	return semaphore_timedwait(mach_sem, time) == KERN_OPERATION_TIMED_OUT;
}

static int receive(mach_msg_option_t option)
{
	struct { mach_msg_header_t header; char space[256]; } message;
	mach_port_t port;
	mach_port_allocate(mach_task_self(), MACH_PORT_RIGHT_RECEIVE, &port);
	int result = mach_msg(&message.header, MACH_RCV_MSG | MACH_RCV_TIMEOUT | option, 0, sizeof(message), port,
		CALL_MS, MACH_PORT_NULL);
	mach_port_mod_refs(mach_task_self(), port, MACH_PORT_RIGHT_RECEIVE, -1);
	return result == MACH_RCV_TIMED_OUT;
}

static int call_receive(void) { return receive(0); }
static int call_receive_interrupt(void) { return receive(MACH_RCV_INTERRUPT); }
static int call_sem_wait(void) { return sem_wait(sem) == 0; }
static int call_read(void) { char byte; return read(fds[0], &byte, 1) == 1; }

static int call_sigsuspend(void)
{
	sigset_t none;
	sigemptyset(&none);
	return sigsuspend(&none) == -1 && errno == EINTR;
}

static int call_sigwait(void)
{
	sigset_t set;
	int sig;
	sigemptyset(&set);
	sigaddset(&set, SIGUSR2);
	return sigwait(&set, &sig) == 0 && sig == SIGUSR2;
}

static const struct
{
	const char* name;
	int (*call)(void);
	enum event event;
} calls[] = {
	{ "poll", call_poll },
	{ "poll$NOCANCEL", call_poll_nocancel },
	{ "poll$NOCANCEL without a timeout", call_poll_forever, BYTE },
	{ "select", call_select },
	{ "select$NOCANCEL", call_select_nocancel },
	{ "nanosleep", call_nanosleep },
	{ "pthread_cond_timedwait", call_cond_wait },
	{ "semaphore_timedwait", call_semaphore_wait },
	{ "mach_msg", call_receive },
	{ "mach_msg, MACH_RCV_INTERRUPT", call_receive_interrupt },
	{ "sem_wait", call_sem_wait, POST },
	{ "read", call_read, BYTE },
	{ "sigwait", call_sigwait, USR2 },
	{ "sigsuspend", call_sigsuspend, USR2 },
};

static void check(int index)
{
	static const char* const names[] = { "SIGUSR1 ignored", "SIGCHLD", "SIGCHLD with a filter" };
	pid_t children[3];
	pthread_t thread;
	sigset_t usr2;

	// Not a property of the filter: on macOS sigsuspend() also returns for a SIGCHLD with its default action.
	if (what != SIGUSR1_IGNORED && calls[index].call == call_sigsuspend)
		return;

	pipe(fds);
	sigemptyset(&usr2);
	sigaddset(&usr2, SIGUSR2);
	sigprocmask(calls[index].event == USR2 ? SIG_BLOCK : SIG_UNBLOCK, &usr2, NULL);
	event = calls[index].event;

	start = now_ms();
	for (int i = 0; i < 3 && what != SIGUSR1_IGNORED; i++)
	{
		children[i] = fork();
		if (children[i] == 0)
		{
			wait_until(CALL_MS / 4 * (i + 1));
			_exit(0);
		}
	}
	pthread_create(&thread, NULL, helper, NULL);
	errno = 0;
	int right = calls[index].call();
	int error = errno;
	double ms = now_ms() - start;
	int ok = right && ms > CALL_MS - 50 && ms < CALL_MS + 300;
	printf("%s: %s, %s: %s after %.0f ms", ok ? "ok" : "FAIL", names[what], calls[index].name,
		right ? "right result" : "wrong result", ms);
	if (!right && error != 0)
		printf(" (errno %d)", error);
	printf("\n");
	fflush(stdout);
	failures += !ok;

	pthread_join(thread, NULL);
	for (int i = 0; i < 3 && what != SIGUSR1_IGNORED; i++)
		waitpid(children[i], NULL, 0);
	close(fds[0]);
	close(fds[1]);
}

static void* add_filter(void* arg)
{
	struct kevent change;
	EV_SET(&change, SIGCHLD, EVFILT_SIGNAL, EV_ADD, 0, 0, NULL);
	kevent(*(int*) arg, &change, 1, NULL, 0, NULL);
	return NULL;
}

int main(int argc, char** argv)
{
	pthread_t thread;
	char name[32];

	signal(SIGUSR1, SIG_IGN);
	signal(SIGUSR2, handler);
	snprintf(name, sizeof(name), "/ignored.%d", getpid());
	sem = sem_open(name, O_CREAT, 0600, 0);
	sem_unlink(name);
	semaphore_create(mach_task_self(), &mach_sem, SYNC_POLICY_FIFO, 0);

	for (what = SIGUSR1_IGNORED; what <= SIGCHLD_FILTER; what++)
	{
		if (argc > 1 && atoi(argv[1]) != what)
			continue;
		if (what == SIGCHLD_FILTER)
		{
			int kq = kqueue();
			pthread_create(&thread, NULL, add_filter, &kq);
			pthread_join(thread, NULL);
		}
		for (int i = 0; i < sizeof(calls) / sizeof(calls[0]); i++)
			check(i);
	}

	printf(failures ? "%d checks FAILED\n" : "all checks passed\n", failures);
	return failures != 0;
}
