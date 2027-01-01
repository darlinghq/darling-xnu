// sendfile(2) on a socket that can no longer send fails without raising SIGPIPE, with or without SO_NOSIGPIPE.
// A header is written as by write(2): it raises SIGPIPE unless the socket has the option.
//
// Each call runs in a forked child, so that a child killed by SIGPIPE is told apart from one that survived.
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <signal.h>
#include <stdio.h>
#include <sys/socket.h>
#include <sys/uio.h>
#include <sys/wait.h>
#include <unistd.h>

static const char *program;

static int make_pair(int tcp, int fds[2]) {
  if (!tcp)
    return socketpair(AF_UNIX, SOCK_STREAM, 0, fds);
  struct sockaddr_in addr = {.sin_len = sizeof(addr), .sin_family = AF_INET};
  socklen_t len = sizeof(addr);
  addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  int l = socket(AF_INET, SOCK_STREAM, 0);
  fds[0] = socket(AF_INET, SOCK_STREAM, 0);
  if (bind(l, (struct sockaddr *)&addr, len) || listen(l, 1) || getsockname(l, (struct sockaddr *)&addr, &len) ||
      connect(fds[0], (struct sockaddr *)&addr, len))
    return -1;
  fds[1] = accept(l, NULL, NULL);
  close(l);
  return fds[1] < 0 ? -1 : 0;
}

// Returns the error, or 0 if the calls went on working.
static int child_main(int tcp, int option, int shut, int header) {
  int fds[2], file = open(program, O_RDONLY);
  char byte = 'x';
  struct iovec iov = {&byte, 1};
  struct sf_hdtr hdtr = {&iov, 1, NULL, 0};
  signal(SIGPIPE, SIG_DFL);
  if (file < 0 || make_pair(tcp, fds) || setsockopt(fds[0], SOL_SOCKET, SO_NOSIGPIPE, &option, sizeof(option)))
    return 100;
  if (shut)
    shutdown(fds[0], SHUT_WR);
  else
    close(fds[1]);
  // On TCP the first data after the peer's close can still be sent.
  for (int i = 0; i < 30; i++) {
    off_t length = 10;
    if (sendfile(file, fds[0], 0, &length, header ? &hdtr : NULL, 0))
      return errno;
    usleep(20000);
  }
  return 0;
}

int main(int argc, char **argv) {
  int failures = 0;
  program = argv[0];
  for (int i = 0; i < 16; i++) {
    int tcp = i & 1, option = i >> 1 & 1, shut = i >> 2 & 1, header = i >> 3, status;
    // macOS reports a peer that has gone with ENOTCONN, before it writes the header.
    if (header && !shut)
      continue;
    pid_t child = fork();
    if (child == 0)
      _exit(child_main(tcp, option, shut, header));
    waitpid(child, &status, 0);
    int ok = header && !option ? WIFSIGNALED(status) && WTERMSIG(status) == SIGPIPE
                               : WIFEXITED(status) && (WEXITSTATUS(status) == EPIPE ||
                                                       (!shut && WEXITSTATUS(status) == ENOTCONN));
    if (!ok) {
      printf("FAIL: %s, %s, %s%s: %s %d\n", tcp ? "tcp" : "socketpair", option ? "SO_NOSIGPIPE" : "no option",
             shut ? "shut down for writing" : "peer closed", header ? ", header" : "",
             WIFSIGNALED(status) ? "signal" : "exit", WIFSIGNALED(status) ? WTERMSIG(status) : WEXITSTATUS(status));
      failures++;
    }
  }
  printf(failures ? "FAILED: %d of 12\n" : "OK\n", failures);
  return failures != 0;
}
