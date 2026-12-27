// F_SETNOSIGPIPE (fcntl(2)) on a pipe or FIFO: a write fails with EPIPE and does not raise SIGPIPE once the
// reader has gone. Without it the default action of SIGPIPE ends the process.
//
// Each write runs in a forked child, so that a child killed by SIGPIPE is told apart from one that survived.
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/uio.h>
#include <sys/wait.h>
#include <unistd.h>

enum kind { PIPE, FIFO, KINDS };
enum how { WRITE, WRITEV, HOWS };
enum prep { NONE, SET, CLEARED, AFTER_A_WRITE, DUP, BEFORE_FORK, REUSED_NUMBER, READER_LEAVES, PREPS };
static const char *const kind_names[] = {"pipe", "fifo"};
static const char *const how_names[] = {"write", "writev"};
static const char *const prep_names[] = {"no option", "option set", "option cleared", "option set, second write",
                                         "option set, dup()", "option set before fork()",
                                         "descriptor number reused after close", "reader leaves during a large write"};

static char large[1 << 20];

static int make_pair(enum kind kind, int *reader, int *writer) {
  if (kind == PIPE) {
    int fds[2];
    if (pipe(fds))
      return -1;
    *reader = fds[0], *writer = fds[1];
    return 0;
  }
  char path[1024];
  const char *dir = getenv("TMPDIR");
  snprintf(path, sizeof(path), "%s/f-setnosigpipe.%d", dir ? dir : "/tmp", getpid());
  unlink(path);
  if (mkfifo(path, 0600))
    return -1;
  *reader = open(path, O_RDONLY | O_NONBLOCK);
  *writer = open(path, O_WRONLY);
  unlink(path);
  return *reader < 0 || *writer < 0 || fcntl(*reader, F_SETFL, 0) ? -1 : 0;
}

static long write_with(enum how how, int fd, size_t size) {
  struct iovec iov[2] = {{large, size / 2}, {large, size - size / 2}};
  return how == WRITE ? write(fd, large, size) : writev(fd, iov, 2);
}

static void *read_a_bit_and_leave(void *reader) {
  char bytes[100];
  usleep(100000);
  read(*(int *)reader, bytes, sizeof(bytes));
  close(*(int *)reader);
  return NULL;
}

static int child_main(enum kind kind, enum how how, enum prep prep) {
  int reader, writer;
  signal(SIGPIPE, SIG_DFL);
  if (make_pair(kind, &reader, &writer))
    return 100;
  if (prep != NONE && fcntl(writer, F_SETNOSIGPIPE, 1))
    return 101;
  if (prep == READER_LEAVES) {
    pthread_t thread;
    pthread_create(&thread, NULL, read_a_bit_and_leave, &reader);
    long written = write_with(how, writer, sizeof(large));
    pthread_join(thread, NULL);
    if (written == sizeof(large))
      return 102;
    return write_with(how, writer, 2) < 0 ? errno : 103;
  }
  if (prep == CLEARED && fcntl(writer, F_SETNOSIGPIPE, 0))
    return 101;
  if (prep == AFTER_A_WRITE && (write_with(how, writer, 2) != 2 || fcntl(writer, F_GETNOSIGPIPE) != 1))
    return 104;
  if (prep == DUP) {
    int copy = dup(writer);
    close(writer);
    writer = copy;
  }
  if (prep == REUSED_NUMBER) {
    close(reader), close(writer);
    if (make_pair(kind, &reader, &writer))
      return 100;
  }
  close(reader);
  if (prep == BEFORE_FORK) {
    int status;
    pid_t inner = fork();
    if (inner == 0)
      _exit(write_with(how, writer, 2) < 0 ? errno : 103);
    waitpid(inner, &status, 0);
    return WIFEXITED(status) ? WEXITSTATUS(status) : 105;
  }
  return write_with(how, writer, 2) < 0 ? errno : 103;
}

static int run_case(enum kind kind, enum how how, enum prep prep) {
  int status, killed = prep == NONE || prep == CLEARED || prep == REUSED_NUMBER;
  fflush(NULL);
  pid_t child = fork();
  if (child == 0)
    _exit(child_main(kind, how, prep));
  if (child < 0 || waitpid(child, &status, 0) != child)
    return 1;
  int ok = killed ? WIFSIGNALED(status) && WTERMSIG(status) == SIGPIPE
                  : WIFEXITED(status) && WEXITSTATUS(status) == EPIPE;
  if (!ok)
    printf("FAIL: %s on a %s, %s: expected %s, got %s %d\n", how_names[how], kind_names[kind], prep_names[prep],
           killed ? "SIGPIPE" : "EPIPE", WIFSIGNALED(status) ? "signal" : "exit",
           WIFSIGNALED(status) ? WTERMSIG(status) : WEXITSTATUS(status));
  return !ok;
}

static int failures;
#define CHECK(x) ((x) ? (void)0 : (void)(failures++, printf("FAIL: line %d: %s\n", __LINE__, #x)))

static volatile sig_atomic_t handled;
static void handler(int number) { handled++; }

static int is_pending(void) {
  sigset_t pending;
  return sigpending(&pending) == 0 && sigismember(&pending, SIGPIPE) == 1;
}

int main(void) {
  for (int kind = 0; kind < KINDS; kind++)
    for (int how = 0; how < HOWS; how++)
      for (int prep = 0; prep < PREPS; prep++)
        failures += run_case(kind, how, prep);

  int fds[2], copy;
  sigset_t set, mask;
  CHECK(pipe(fds) == 0);
  CHECK(fcntl(fds[1], F_GETNOSIGPIPE) == 0);
  CHECK(fcntl(fds[1], F_SETNOSIGPIPE, 42) == 0 && fcntl(fds[1], F_GETNOSIGPIPE) == 1);
  CHECK(fcntl(fds[0], F_GETNOSIGPIPE) == 0);
  CHECK((copy = dup(fds[1])) >= 0 && fcntl(copy, F_GETNOSIGPIPE) == 1);
  CHECK(fcntl(-1, F_SETNOSIGPIPE, 1) == -1 && errno == EBADF);
  close(fds[0]);

  // A handler is not called either, and the signal mask is the caller's again.
  signal(SIGPIPE, handler);
  for (int how = 0; how < HOWS; how++) {
    CHECK(write_with(how, fds[1], 2) == -1 && errno == EPIPE);
    CHECK(sigprocmask(SIG_BLOCK, NULL, &mask) == 0 && !sigismember(&mask, SIGPIPE));
  }
  CHECK(handled == 0);

  // With SIGPIPE blocked the write leaves none pending, and one that was pending stays.
  sigemptyset(&set);
  sigaddset(&set, SIGPIPE);
  sigprocmask(SIG_BLOCK, &set, NULL);
  CHECK(write_with(WRITE, fds[1], 2) == -1 && errno == EPIPE && !is_pending());
  CHECK(sigprocmask(SIG_BLOCK, NULL, &mask) == 0 && sigismember(&mask, SIGPIPE));
  raise(SIGPIPE);
  CHECK(write_with(WRITE, fds[1], 2) == -1 && errno == EPIPE && is_pending());
  sigprocmask(SIG_UNBLOCK, &set, NULL);
  CHECK(handled == 1);

  printf(failures ? "FAILED: %d\n" : "OK\n", failures);
  return failures != 0;
}
