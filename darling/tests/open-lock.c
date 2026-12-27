// O_EXLOCK and O_SHLOCK of open(2): the lock of flock(2), taken before O_TRUNC has an effect.
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <unistd.h>

static int failures;
static char path[1024];

static void check(int condition, const char* what)
{
	if (!condition) {
		printf("FAIL: %s\n", what);
		failures++;
	}
}

// 0 if the open succeeds (and is closed again), or errno
static int try(int flags)
{
	int fd = open(path, flags | O_NONBLOCK, 0600);
	if (fd < 0)
		return errno;
	close(fd);
	return 0;
}

static long size(void)
{
	struct stat status;
	return stat(path, &status) < 0 ? -1 : (long)status.st_size;
}

static void on_alarm(int signal) { (void)signal; }

static void* open_and_wait(void* unused)
{
	(void)unused;
	open(path, O_RDWR | O_EXLOCK);
	return NULL;
}

int main(void)
{
	int status;
	snprintf(path, sizeof path, "%s/open-lock.%d", getenv("TMPDIR") ? getenv("TMPDIR") : "/tmp", getpid());

	int exclusive = open(path, O_CREAT | O_RDWR | O_EXLOCK, 0600);
	check(exclusive >= 0, "create with O_EXLOCK");
	check(write(exclusive, "hello", 5) == 5, "write");
	check(try(O_RDWR | O_EXLOCK) == EWOULDBLOCK, "O_EXLOCK against O_EXLOCK: EWOULDBLOCK");
	check(try(O_RDONLY | O_SHLOCK) == EWOULDBLOCK, "O_SHLOCK against O_EXLOCK: EWOULDBLOCK");
	check(try(O_RDONLY) == 0, "no lock asked for: opens");
	check(try(O_RDWR | O_TRUNC | O_EXLOCK) == EWOULDBLOCK && size() == 5, "O_TRUNC without the lock: not truncated");
	check(try(O_RDWR | O_CREAT | O_TRUNC | O_EXLOCK) == EWOULDBLOCK && size() == 5, "O_CREAT | O_TRUNC without the lock: not truncated");
	check(try(O_RDONLY | O_TRUNC | O_SHLOCK) == EWOULDBLOCK && size() == 5, "O_RDONLY | O_TRUNC without the lock: not truncated");
	int next = dup(0);
	check(next == exclusive + 1, "a failed open leaves no descriptor");
	close(next);

	// the same lock as flock()
	int plain = open(path, O_RDWR);
	check(flock(plain, LOCK_SH | LOCK_NB) == -1 && errno == EWOULDBLOCK, "flock() sees the lock of open()");
	check(flock(exclusive, LOCK_UN) == 0 && flock(plain, LOCK_EX | LOCK_NB) == 0, "flock(LOCK_UN) releases it");
	check(try(O_RDWR | O_EXLOCK) == EWOULDBLOCK, "open() sees the lock of flock()");
	close(plain);
	close(exclusive);

	int shared = open(path, O_RDONLY | O_SHLOCK | O_NONBLOCK);
	check(shared >= 0 && try(O_RDONLY | O_SHLOCK) == 0, "two shared locks");
	check(try(O_RDONLY | O_EXLOCK) == EWOULDBLOCK, "O_EXLOCK against O_SHLOCK: EWOULDBLOCK");
	close(shared);
	int both = open(path, O_RDONLY | O_SHLOCK | O_EXLOCK | O_NONBLOCK);
	check(both >= 0 && try(O_RDONLY | O_SHLOCK) == EWOULDBLOCK, "both flags: an exclusive lock");
	int copy = dup(both);
	close(both);
	check(try(O_RDONLY | O_SHLOCK) == EWOULDBLOCK, "the lock lasts until the last descriptor is closed");
	close(copy);
	check(try(O_RDONLY | O_EXLOCK) == 0, "closed: released");
	int directory = open("/tmp/.", O_RDONLY | O_DIRECTORY | O_SHLOCK | O_NONBLOCK);
	check(directory >= 0, "a directory");
	close(directory);

	// waiting
	fflush(stdout);
	exclusive = openat(AT_FDCWD, path, O_RDWR | O_EXLOCK);
	pid_t child = fork();
	if (child == 0) {
		close(exclusive);
		_exit(open(path, O_RDWR | O_TRUNC | O_EXLOCK) >= 0 && size() == 0 ? 0 : 1);
	}
	usleep(300000);
	check(waitpid(child, &status, WNOHANG) == 0 && size() == 5, "open() waits for the lock, and has not truncated yet");
	close(exclusive);
	waitpid(child, &status, 0);
	check(status == 0, "it gets the lock, then truncates");

	exclusive = open(path, O_RDWR | O_EXLOCK);
	child = fork();
	if (child == 0) {
		struct sigaction action = { .sa_handler = on_alarm };
		struct itimerval timer = { .it_value = { .tv_usec = 200000 } };
		close(exclusive);
		sigaction(SIGALRM, &action, NULL);
		setitimer(ITIMER_REAL, &timer, NULL);
		_exit(open(path, O_RDWR | O_EXLOCK) == -1 && errno == EINTR ? 0 : 1);
	}
	usleep(600000);
	status = -1;
	check(waitpid(child, &status, WNOHANG) == child && status == 0, "a signal interrupts the wait: EINTR");
	close(exclusive);
	if (status == -1)
		waitpid(child, &status, 0);

	exclusive = open(path, O_RDWR | O_EXLOCK);
	pthread_t thread;
	void* result = NULL;
	pthread_create(&thread, NULL, open_and_wait, NULL);
	usleep(200000);
	pthread_cancel(thread);
	usleep(200000);
	next = dup(0);
	check(next == exclusive + 1, "a cancelled open leaves no descriptor");
	close(next);
	close(exclusive);
	pthread_join(thread, &result);
	check(result == PTHREAD_CANCELED, "the wait is a cancellation point");

	exclusive = open(path, O_WRONLY | O_CREAT | O_TRUNC | O_EXLOCK, 0400);
	check(exclusive >= 0, "O_TRUNC of a writable file");
	close(exclusive);
	unlink(path);
	exclusive = open(path, O_WRONLY | O_CREAT | O_TRUNC | O_EXLOCK, 0400);
	check(exclusive >= 0, "O_CREAT | O_TRUNC of a new file that the mode makes read-only");
	close(exclusive);
	unlink(path);

	if (failures) {
		printf("%d failure(s)\n", failures);
		return 1;
	}
	printf("PASS\n");
	return 0;
}
