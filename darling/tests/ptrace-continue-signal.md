# ptrace PT_CONTINUE signal delivery and errors

Build `ptrace-continue-signal.c` as a Darwin executable against libSystem with the configured Darling toolchain and run it under Darling. No display is needed.

The program forks tracees that call `PT_TRACE_ME` and stop themselves with `SIGSTOP`, then resumes them with `PT_CONTINUE`:

- `PT_CONTINUE(pid, (caddr_t)1, SIGUSR1)` resumes the tracee and `SIGUSR1` (BSD number 30, Linux 10) runs its handler.
- `PT_CONTINUE(pid, (caddr_t)1, 0)` resumes it and delivers nothing.
- `SIGKILL` kills it.

Error results, as BSD errnos:

| Call | Result |
|------|--------|
| pid 0 or 1 | `EPERM` (pid 0 must not reach `kill(0, ...)`, which would signal the whole process group) |
| a process this one does not trace | `EPERM` |
| a process that does not exist, or an exited child that has not been reaped | `ESRCH` |
| a tracee that is not stopped | `EBUSY` |
| resume address other than `(caddr_t)1` | `ENOTSUP` (45 on Darwin, 95 on Linux) |
| signal `NSIG` or `-1` | `EINVAL` |
| unknown request | `EINVAL` |

A failed call leaves the tracee stopped (checked with `WNOHANG | WCONTINUED`).

The expected results were observed on macOS 26.7.3 and Mac OS X 10.14.4 (x86_64), where the test passes. A successful run prints `PASS: PT_CONTINUE signal delivery and errors`.

Where Darling differs from macOS (not covered by the test):

- "Traced by this process" is approximated by "attached by this process, or its child": darlingserver has no query for another process's tracer. A child that is not traced is accepted where macOS answers `EPERM`, and a process traced by another one gives `EPERM` where macOS gives `EBUSY`.
- Only a `PT_TRACE_ME` child is checked for being stopped. A process attached with `PT_ATTACHEXC` is held by its exception handling, which Linux does not see as a stop.
- macOS discards a signal passed to `PT_CONTINUE` from a `SIGSTOP` stop when the tracee has no handler for it (`SIGTERM` does not terminate it, `SIGTSTP` does not stop it again); only `SIGKILL` and signals with a handler take effect. Darling delivers the signal, so its default action happens. The tracer cannot see the tracee's signal handlers.
- `SIGEMT` is `EINVAL`, before the tracee is resumed, as Darling's `kill()` answers it: Linux has no such signal. macOS delivers it.
