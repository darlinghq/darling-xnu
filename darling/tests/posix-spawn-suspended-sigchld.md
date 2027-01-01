# POSIX_SPAWN_START_SUSPENDED sends its parent no SIGCHLD

Build `posix-spawn-suspended-sigchld.c` as a Darwin executable (x86_64 and i386) and run it in the guest.

A thread of the test blocks in `read()` on a pipe while the main thread has a `SIGCHLD` handler installed
without `SA_RESTART`. The test then spawns `/usr/bin/true` with `POSIX_SPAWN_START_SUSPENDED` and checks:

- no `SIGCHLD` arrives for the suspended start, and the blocked `read()` is not interrupted;
- `waitid(P_PID, WSTOPPED | WNOHANG | WNOWAIT)` reports `CLD_STOPPED` with status 0 (no stop signal);
- `waitpid(WUNTRACED | WNOHANG)` reports the child stopped with stop signal 0, and only once;
- after `kill(SIGCONT)`, `waitpid(WCONTINUED)` reports the resume, then the child exits with status 0.

Reference behaviour: the test passes on Mac OS X 10.14.4 (x86_64 and i386) and on macOS 26.7.3 (x86_64).
On XNU the suspended start suspends the task and sends no signal. Darling used to stop the child with a
Linux `SIGSTOP`, so the parent got a `SIGCHLD` (`CLD_STOPPED`) that interrupted its blocking calls with `EINTR`.
