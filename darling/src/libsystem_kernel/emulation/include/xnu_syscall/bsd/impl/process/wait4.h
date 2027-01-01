#ifndef LINUX_WAIT4_H
#define LINUX_WAIT4_H

#include <stdbool.h>

long sys_wait4(int pid, int* status, int options, void* rusage);
long sys_wait4_nocancel(int pid, int* status, int options, void* rusage);

// The stop at start-up of a child started suspended, or its resume from that stop, as darlingserver records them for
// a wait for `pid` (as in wait4) that asks for stopped (`stopped`) and/or continued (`continued`) children. Returns
// the child's pid and sets *event (1: stopped, 2: continued), or returns 0 if there is none. *pending says whether
// a child may still have one. `consume` marks the returned event as reported.
int wait_start_stop_event(int pid, bool stopped, bool continued, bool consume, int* event, bool* pending);

#define DARLING_WAIT_NORESTART 0x20000

#endif // LINUX_WAIT4_H
