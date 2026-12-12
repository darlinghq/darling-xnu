#ifndef LINUX_POSIX_SPAWN_H
#define LINUX_POSIX_SPAWN_H

#include <sys/spawn_internal.h>

long sys_posix_spawn(int* pid, const char* path, const struct _posix_spawn_args_desc* desc,
		char** argvp, char** envp);

#endif // LINUX_POSIX_SPAWN_H
