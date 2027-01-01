#ifndef LINUX_EXECVE_H
#define LINUX_EXECVE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

long sys_execve(const char* fname, const char** argvp, const char** envp);
long sys_execve_with_spawn_options(const char* fname, const char** argvp, const char** envp,
		const bool* materialize, uint64_t ports_ticket, const void* requirement, size_t requirement_size, bool disclaim);

#endif // LINUX_EXECVE_H
