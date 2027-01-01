#ifndef LINUX_KILL_H
#define LINUX_KILL_H

long sys_kill(int pid, int signum, int posix);
// kill() of the process `pidfd` refers to; `pid` is that process's pid.
long sys_pidfd_kill(int pidfd, int pid, int signum);

#endif // LINUX_KILL_H
