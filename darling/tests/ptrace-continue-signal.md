# ptrace PT_CONTINUE signal delivery and errors

Build `ptrace-continue-signal.c` as a Darwin executable against libSystem with the configured Darling toolchain and run it under Darling. No display is needed.

The program forks tracees that call `PT_TRACE_ME` and stop themselves with `SIGSTOP`, then resumes them with `PT_CONTINUE`:

- `PT_CONTINUE(pid, (caddr_t)1, SIGUSR1)` resumes the tracee and `SIGUSR1` (BSD number 30, Linux 10) runs its handler.
- `PT_CONTINUE(pid, (caddr_t)1, 0)` resumes it and delivers nothing.
- `SIGTERM` and `SIGKILL` end the tracee with that signal; `SIGTSTP` stops it again.

Error results, as BSD errnos:

| Call | Result |
|------|--------|
| pid 0 or 1 | `EPERM` (pid 0 must not reach `kill(0, ...)`, which would signal the whole process group) |
| a process this one neither attached to nor spawned | `EPERM` |
| a process that does not exist | `ESRCH` |
| resume address other than `(caddr_t)1` | `ENOTSUP` (45 on Darwin, 95 on Linux) |
| signal `NSIG` or `-1` | `EINVAL` |
| `SIGEMT` (Darwin only, no Linux number) | `EINVAL` before the tracee is resumed (Darling specific: XNU delivers it) |
| unknown request | `EINVAL` |

A failed call leaves the tracee stopped (checked with `WNOHANG | WCONTINUED`).

The expected results are those of `bsd/kern/mach_process.c` in this repository (public XNU source) for `PT_CONTINUE`. They were not compared with a macOS run, and the `ptrace(2)` man page was not available when this was written. "Traced by this process" is approximated by "attached by this process, or its child", so a child that never called `PT_TRACE_ME` is accepted where XNU says `EPERM`; an unreaped zombie child is accepted where XNU says `ESRCH`. The "stopped" precondition of XNU (`EBUSY` when the tracee is not stopped) and the `EBUSY` for a process traced by someone else are not implemented and not tested: darlingserver has no query for another process's tracer, and a process held by `PT_ATTACHEXC` exception handling is not stopped in the Linux sense.

A successful run prints `PASS: PT_CONTINUE signal delivery and errors`.
