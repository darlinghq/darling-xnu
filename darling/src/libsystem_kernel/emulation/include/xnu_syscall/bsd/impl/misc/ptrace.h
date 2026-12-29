#ifndef LINUX_PTRACE_H
#define LINUX_PTRACE_H

#include <stdbool.h>

#define XNU_PT_PTRACE_ME 0
#define XNU_PT_CONTINUE 7
#define XNU_PT_KILL 8
#define XNU_PT_ATTACH 10
#define XNU_PT_ATTACHEXC 14
#define XNU_PT_DETACH 11
#define XNU_PT_SIGEXC 12
#define XNU_PT_THUPDATE 13
#define XNU_PT_DENY_ATTACH 31

long sys_ptrace(int request, int pid, void* addr, int data);

// Processes this process attached to with PT_ATTACH/PT_ATTACHEXC and has not detached from.
// Like the effective parent XNU makes of a tracer, they can be waited for with wait4()
// even though they are not children in the Linux sense.
//
// Waits for the exit of a traced process matching `pid` (a process ID, or -1 for any).
// Returns the process ID and sets *bsd_status (BSD wait status format) once it has exited,
// 0 if `nohang` and none has exited yet, or a negative Linux errno (-ECHILD if no traced
// process matches).
long ptrace_wait_tracee(int pid, int* bsd_status, int nohang);

// Whether a wait4() for `pid` (a process ID, or -1 for any) can see a traced process: one attached with PT_ATTACH or
// PT_ATTACHEXC matches.
bool ptrace_has_tracee(int pid);

// XNU holds a traced process stopped while its debugger handles a signal exception, and wait4() of the debugger
// reports that stop once (bsd/kern/kern_sig.c, bsd/kern/kern_exit.c). Linux shows no stop for it, as the process runs
// its signal handler meanwhile, so darlingserver tracks it. Returns the process ID of a traced process matching `pid`
// that is in such a stop nobody has reported yet and sets *bsd_status to its wait status (W_STOPCODE), or 0 if there is
// none.
long ptrace_wait_tracee_stop(int pid, int* bsd_status);

// Forgets an attached process that has exited, so that waits stop looking for it.
void ptrace_forget_tracee(int pid);

// The state of a process from /proc/<pid>/stat: the state letter ('R', 'S', 'T', 'Z', ...), or 0 if it cannot be read
// (for example because the process is gone). For a process that has exited, *out_exit_code is its exit status in the
// Linux wait status format, or 0 if it cannot be known.
char tracee_proc_state(int pid, int* out_exit_code);

// The BSD wait status for the Linux one of a child that has exited.
int exit_status_linux_to_bsd(int linux_status);

#endif // LINUX_PTRACE_H
