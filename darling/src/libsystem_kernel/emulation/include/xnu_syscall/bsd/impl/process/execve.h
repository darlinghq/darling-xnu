#ifndef LINUX_EXECVE_H
#define LINUX_EXECVE_H

#include <stddef.h>

long sys_execve(const char* fname, const char** argvp, const char** envp);
long sys_execve_with_launch_requirement(const char* fname, const char** argvp, const char** envp,
	const void* requirement, size_t requirement_size);


#endif // LINUX_EXECVE_H
