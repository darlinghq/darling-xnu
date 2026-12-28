// The 32-bit slices export select() and pselect() a second time under the UNIX 2003 names, a cancellation point and
// a non-cancelable one. 64-bit processes have other names; there is nothing to check for them.
//
// Build: clang -arch i386 -o select-unix2003 select-unix2003.c
// Exits with 0 if every check passed.

#include <dlfcn.h>
#include <errno.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/select.h>
#include <sys/time.h>
#include <unistd.h>

static int failures;

#define CHECK(c, what) do { int ok = (c); printf("%s: %s: %s\n", ok ? "ok" : "FAIL", name, what); failures += !ok; } while (0)

#ifndef __LP64__

typedef int (*select_fn)(int, fd_set*, fd_set*, fd_set*, struct timeval*);
typedef int (*pselect_fn)(int, fd_set*, fd_set*, fd_set*, const struct timespec*, const sigset_t*);

static int fds[2];
static select_fn blocking;

static void* block(void* arg)
{
	fd_set set;
	struct timeval limit = { 1, 0 };

	FD_ZERO(&set);
	FD_SET(fds[0], &set);
	pthread_cancel(pthread_self());
	blocking(fds[0] + 1, &set, NULL, NULL, &limit);
	return NULL;
}

// Calls the function with a pending cancellation; returns whether the thread ended in it.
static int cancels(select_fn function)
{
	pthread_t thread;
	void* result = NULL;

	blocking = function;
	pthread_create(&thread, NULL, block, NULL);
	pthread_join(thread, &result);
	return result == PTHREAD_CANCELED;
}

static void check_select(const char* name, int cancelable)
{
	select_fn function = (select_fn) dlsym(RTLD_DEFAULT, name);
	fd_set set;
	struct timeval limit = { 0, 1000 };

	CHECK(function != NULL, "exported");
	if (function == NULL)
		return;

	FD_ZERO(&set);
	FD_SET(fds[0], &set);
	CHECK(function(fds[0] + 1, &set, NULL, NULL, &limit) == 0 && !FD_ISSET(fds[0], &set), "times out");

	write(fds[1], "x", 1);
	FD_SET(fds[0], &set);
	limit.tv_sec = 1;
	CHECK(function(fds[0] + 1, &set, NULL, NULL, &limit) == 1 && FD_ISSET(fds[0], &set), "reports data");
	char byte;
	read(fds[0], &byte, 1);

	errno = 0;
	CHECK(function(FD_SETSIZE + 1, NULL, NULL, NULL, &limit) == -1 && errno == EINVAL,
		"more descriptors than FD_SETSIZE are EINVAL");
	CHECK(cancels(function) == cancelable, cancelable ? "a cancellation point" : "not a cancellation point");
}

static void check_pselect(const char* name)
{
	pselect_fn function = (pselect_fn) dlsym(RTLD_DEFAULT, name);
	fd_set set;
	struct timespec limit = { 0, 1000000 };

	CHECK(function != NULL, "exported");
	if (function == NULL)
		return;

	FD_ZERO(&set);
	FD_SET(fds[0], &set);
	CHECK(function(fds[0] + 1, &set, NULL, NULL, &limit, NULL) == 0 && !FD_ISSET(fds[0], &set), "times out");
}

#endif

int main(void)
{
#ifndef __LP64__
	pipe(fds);
	check_select("select$UNIX2003", 1);
	check_select("select$NOCANCEL$UNIX2003", 0);
	check_pselect("pselect$UNIX2003");
	check_pselect("pselect$NOCANCEL$UNIX2003");
#endif
	printf(failures ? "%d checks FAILED\n" : "all checks passed\n", failures);
	return failures != 0;
}
