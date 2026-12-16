#ifndef LINUX_EXECVE_H
#define LINUX_EXECVE_H

#include <stdbool.h>

long sys_execve(const char* fname, const char** argvp, const char** envp);
long sys_execve_with_dataless_policy(const char* fname, const char** argvp, const char** envp,
		const bool* materialize);

#endif // LINUX_EXECVE_H
