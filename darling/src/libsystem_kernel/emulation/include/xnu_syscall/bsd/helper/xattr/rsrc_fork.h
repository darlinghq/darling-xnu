/*
 * Copyright (C) 2026 Lubos Dolezel
 *
 * The resource fork of a file through the path "<file>/..namedfork/rsrc" (see rsrc_fork.c).
 */
#ifndef DARLING_EMULATION_RSRC_FORK_H
#define DARLING_EMULATION_RSRC_FORK_H

#include <darling/emulation/linux_premigration/linux-syscalls/linux.h>

struct linux_stat;

// What the functions that take a path return for a path that is not a fork path: the caller reports what it had.
#define RSRC_NOT_FORK (-100000L)

// The number of descriptors of forks that the process has: 0 keeps every other function below out of the way.
extern int rsrc_fork_count;

// Paths. `dfd` is the host directory descriptor for a relative path, `path` the guest path. They return
// RSRC_NOT_FORK, or the BSD result of the call on the fork.
long rsrc_fork_open(int dfd, const char* path, int bsd_flags, int linux_flags);
long rsrc_fork_stat(int dfd, const char* path, struct linux_stat* st, int nofollow);
long rsrc_fork_access(int dfd, const char* path, int amode);
long rsrc_fork_unlink(int dfd, const char* path);
// for the calls that macOS refuses on a fork
long rsrc_fork_refused(int dfd, const char* path);

// Descriptors. rsrc_fork_close writes back and forgets (before the descriptor is closed or replaced);
// rsrc_fork_sync writes back; both return 0 or a BSD error.
long rsrc_fork_close(int fd);
long rsrc_fork_sync(int fd);
void rsrc_fork_dup(int oldfd, int newfd);
void rsrc_fork_flush_all(void);
// 1 if fd is a fork: st is then what fstat reports for it
int rsrc_fork_fstat(int fd, struct linux_stat* st);
int rsrc_fork_is(int fd);
// F_GETPATH: 1 if fd is a fork (*result is 0 or a Linux errno), else 0
int rsrc_fork_getpath(int fd, char* out, unsigned long size, long* result);

#endif
