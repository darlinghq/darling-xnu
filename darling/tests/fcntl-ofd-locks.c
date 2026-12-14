// Open file description locks and timed locks of fcntl(2): F_OFD_SETLK, F_OFD_GETLK,
// F_OFD_SETLKWTIMEOUT and F_SETLKWTIMEOUT. See fcntl-ofd-locks.md for the xnu behaviour checked.
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <sys/wait.h>
#include <unistd.h>

// bsd/sys/fcntl.h declares these as PRIVATE, so the SDK does not have them.
#ifndef F_OFD_SETLK
#define F_OFD_SETLK 90
#define F_OFD_SETLKW 91
#define F_OFD_GETLK 92
#define F_OFD_SETLKWTIMEOUT 93
#endif

#define CHECK(x)                                                               \
  do {                                                                         \
    if (!(x)) {                                                                \
      fprintf(stderr, "line %d: %s errno=%d\n", __LINE__, #x, errno);          \
      return 1;                                                                \
    }                                                                          \
  } while (0)

// The byte SQLite takes its locks on.
#define LOCK_OFF 0x40000000LL

static long long now_ms(void) {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static struct flock make_lock(short type, long long start) {
  struct flock fl;
  memset(&fl, 0, sizeof(fl));
  fl.l_type = type;
  fl.l_whence = SEEK_SET;
  fl.l_start = start;
  fl.l_len = 1;
  return fl;
}

static int lock(int fd, int cmd, short type, long long start) {
  struct flock fl = make_lock(type, start);
  return fcntl(fd, cmd, &fl);
}

static int lock_timeout(int fd, int cmd, short type, long long start, long sec, long nsec) {
  struct flocktimeout ft;
  memset(&ft, 0, sizeof(ft));
  ft.fl = make_lock(type, start);
  ft.timeout.tv_sec = sec;
  ft.timeout.tv_nsec = nsec;
  return fcntl(fd, cmd, &ft);
}

// Forks a child that takes the OFD write lock on its own descriptor, tells the parent through a pipe,
// holds the lock for hold_ms and exits. Returns the child's pid once the lock is held, or -1.
static pid_t hold_lock_child(const char *path, long long start, int hold_ms) {
  int p[2];
  if (pipe(p) != 0)
    return -1;
  pid_t pid = fork();
  if (pid < 0) {
    close(p[0]);
    close(p[1]);
    return -1;
  }
  if (pid == 0) {
    int fd = open(path, O_RDWR);
    if (fd < 0 || lock(fd, F_OFD_SETLK, F_WRLCK, start) != 0)
      _exit(2);
    if (write(p[1], "x", 1) != 1)
      _exit(3);
    usleep(hold_ms * 1000);
    _exit(0);
  }
  char c;
  int got = read(p[0], &c, 1);
  close(p[0]);
  close(p[1]);
  if (got != 1) {
    waitpid(pid, NULL, 0);
    return -1;
  }
  return pid;
}

static int reap_ok(pid_t pid) {
  int st;
  return waitpid(pid, &st, 0) == pid && WIFEXITED(st) && WEXITSTATUS(st) == 0;
}

int main(void) {
  char path[64];
  snprintf(path, sizeof(path), "/private/tmp/fcntl-ofd-locks-%d", (int)getpid());
  int a = open(path, O_RDWR | O_CREAT | O_TRUNC, 0600);
  int b = open(path, O_RDWR);
  CHECK(a >= 0 && b >= 0);

  // 1. OFD locks conflict between descriptions even inside one process.
  CHECK(lock(a, F_OFD_SETLK, F_WRLCK, LOCK_OFF) == 0);
  errno = 0;
  CHECK(lock(b, F_OFD_SETLK, F_WRLCK, LOCK_OFF) == -1 && errno == EAGAIN);
  struct flock fl = make_lock(F_WRLCK, LOCK_OFF);
  CHECK(fcntl(b, F_OFD_GETLK, &fl) == 0);
  CHECK(fl.l_type == F_WRLCK && fl.l_start == LOCK_OFF && fl.l_len == 1);

  // 2. Unlocking on A frees the byte for B.
  CHECK(lock(a, F_OFD_SETLK, F_UNLCK, LOCK_OFF) == 0);
  CHECK(lock(b, F_OFD_SETLK, F_WRLCK, LOCK_OFF) == 0);
  fl = make_lock(F_WRLCK, LOCK_OFF);
  CHECK(fcntl(a, F_OFD_GETLK, &fl) == 0 && fl.l_type == F_WRLCK);
  fl = make_lock(F_WRLCK, LOCK_OFF);
  CHECK(fcntl(b, F_OFD_GETLK, &fl) == 0 && fl.l_type == F_UNLCK);

  // 3. B still holds it: a timed wait on A gives up with ETIMEDOUT after about the timeout.
  long long t0 = now_ms();
  errno = 0;
  CHECK(lock_timeout(a, F_OFD_SETLKWTIMEOUT, F_WRLCK, LOCK_OFF, 0, 100 * 1000000L) == -1 && errno == ETIMEDOUT);
  long long waited = now_ms() - t0;
  CHECK(waited >= 90 && waited < 2000);

  // 4. A timed lock on a free byte succeeds, process-associated or not.
  CHECK(lock_timeout(a, F_SETLKWTIMEOUT, F_WRLCK, LOCK_OFF + 1, 1, 0) == 0);
  close(a);
  close(b);
  int c = open(path, O_RDWR);
  CHECK(c >= 0);
  CHECK(lock_timeout(c, F_OFD_SETLKWTIMEOUT, F_WRLCK, LOCK_OFF, 0, 0) == 0);
  close(c);

  // 5. A write lock needs a descriptor open for writing.
  int r = open(path, O_RDONLY);
  CHECK(r >= 0);
  errno = 0;
  CHECK(lock(r, F_OFD_SETLK, F_WRLCK, LOCK_OFF) == -1 && errno == EBADF);
  close(r);

  // 6. A wait that ends because the holder lets go succeeds after about the holder's hold time.
  pid_t child = hold_lock_child(path, LOCK_OFF, 50);
  CHECK(child > 0);
  int d = open(path, O_RDWR);
  CHECK(d >= 0);
  t0 = now_ms();
  CHECK(lock_timeout(d, F_OFD_SETLKWTIMEOUT, F_WRLCK, LOCK_OFF, 2, 0) == 0);
  waited = now_ms() - t0;
  CHECK(waited >= 40 && waited < 1500);
  CHECK(reap_ok(child));
  CHECK(lock(d, F_OFD_SETLK, F_UNLCK, LOCK_OFF) == 0);

  // 7. A zero timeout has no deadline in xnu, so it waits for the holder as F_OFD_SETLKW does.
  child = hold_lock_child(path, LOCK_OFF, 50);
  CHECK(child > 0);
  t0 = now_ms();
  CHECK(lock_timeout(d, F_OFD_SETLKWTIMEOUT, F_WRLCK, LOCK_OFF, 0, 0) == 0);
  waited = now_ms() - t0;
  CHECK(waited >= 40 && waited < 1500);
  CHECK(reap_ok(child));
  close(d);

  // 8. F_SETLKWTIMEOUT takes process-associated locks, which do not conflict inside one process.
  int p1 = open(path, O_RDWR);
  int p2 = open(path, O_RDWR);
  CHECK(p1 >= 0 && p2 >= 0);
  CHECK(lock(p1, F_SETLK, F_WRLCK, LOCK_OFF + 2) == 0);
  t0 = now_ms();
  CHECK(lock_timeout(p2, F_SETLKWTIMEOUT, F_WRLCK, LOCK_OFF + 2, 0, 100 * 1000000L) == 0);
  CHECK(now_ms() - t0 < 90);
  close(p1);
  close(p2);

  unlink(path);
  printf("PASS fcntl ofd locks\n");
  return 0;
}
