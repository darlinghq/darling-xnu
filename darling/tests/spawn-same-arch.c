// Copyright (C) 2026 Lubos Dolezel
//
// Which half of a universal program runs when a process starts it without naming an architecture: an ARM64 process gets
// the ARM64 half and an x86_64 process the x86_64 one. An explicit list (posix_spawnattr_setbinpref_np, which arch(1)
// uses) and the exec affinity come before that, and a program without the preferred half still starts.
//
// Sources: Apple's "About the Rosetta translation environment" (the system prefers the arm64 half of a universal
// program on Apple silicon), which is what an ARM64 program expects of the machine it runs on;
// posix_spawnattr_setbinpref_np(3) for the lists. That a translated ARM64 process of Darling, on an x86_64 host, passes
// its architecture on like this is inferred from the former. It has not been compared with a macOS run.
//
// Build for both architectures and join them:
//   clang -arch x86_64 -arch arm64 -o spawn-same-arch darling/tests/spawn-same-arch.c
// Exits 0 on success, 1 on failure, and 77 where the other half cannot run (no translation for it).

#include <errno.h>
#include <fcntl.h>
#include <spawn.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <mach/machine.h>
#include <mach-o/dyld.h>
#include <mach-o/fat.h>
#include <sys/stat.h>
#include <sys/sysctl.h>
#include <sys/wait.h>

extern char** environ;

#if defined(__aarch64__)
#define OWN_TYPE CPU_TYPE_ARM64
#define OTHER_TYPE CPU_TYPE_X86_64
#define OWN_NAME "arm64"
#else
#define OWN_TYPE CPU_TYPE_X86_64
#define OTHER_TYPE CPU_TYPE_ARM64
#define OWN_NAME "x86_64"
#endif

enum { RAN_X86_64 = 20, RAN_ARM64 = 21, SKIPPED = 77 };

static int ran(cpu_type_t type)
{
	return type == CPU_TYPE_ARM64 ? RAN_ARM64 : RAN_X86_64;
}

static int failures;

static void check(int got, int expected, const char* what)
{
	if (got != expected)
		failures++;
	printf("%s: %s parent: %s (%d, expected %d)\n", got == expected ? "PASS" : "FAIL", OWN_NAME, what, got, expected);
}

static int wait_for(pid_t pid)
{
	int status;
	while (waitpid(pid, &status, 0) != pid) {
		if (errno != EINTR)
			return -1;
	}
	return WIFEXITED(status) ? WEXITSTATUS(status) : -WTERMSIG(status);
}

// Starts path with a role, and with a list of architectures unless there is none. Its exit status, or 1000 + the error.
static int spawn_program(const char* path, const char* role, const cpu_type_t* list, size_t count)
{
	char* args[] = { (char*) path, (char*) role, NULL };
	posix_spawnattr_t attr;
	size_t used = 0;
	pid_t pid;

	posix_spawnattr_init(&attr);
	if (count != 0 && (posix_spawnattr_setbinpref_np(&attr, count, (cpu_type_t*) list, &used) != 0 || used != count))
		return -1;
	const int error = posix_spawn(&pid, path, NULL, &attr, args, environ);
	posix_spawnattr_destroy(&attr);
	return error ? 1000 + error : wait_for(pid);
}

static int fork_and_exec(const char* path)
{
	const pid_t pid = fork();
	if (pid == 0) {
		execl(path, path, "report", (char*) NULL);
		_exit(1);
	}
	return pid < 0 ? -1 : wait_for(pid);
}

// Writes the half of the universal file for one architecture to a file of its own.
static bool write_half(const char* universal, cpu_type_t type, const char* path)
{
	struct fat_header header;
	struct fat_arch arch;
	bool done = false;
	const int in = open(universal, O_RDONLY);
	if (in < 0 || read(in, &header, sizeof(header)) != sizeof(header) || OSSwapBigToHostInt32(header.magic) != FAT_MAGIC)
		return false;
	for (uint32_t i = 0; i < OSSwapBigToHostInt32(header.nfat_arch) && !done; i++) {
		if (pread(in, &arch, sizeof(arch), sizeof(header) + i * sizeof(arch)) != sizeof(arch))
			break;
		if ((cpu_type_t) OSSwapBigToHostInt32(arch.cputype) != type)
			continue;
		const size_t size = OSSwapBigToHostInt32(arch.size);
		char* data = malloc(size);
		const int out = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0755);
		done = data != NULL && out >= 0 && pread(in, data, size, OSSwapBigToHostInt32(arch.offset)) == (ssize_t) size
			&& write(out, data, size) == (ssize_t) size && close(out) == 0;
		free(data);
	}
	close(in);
	return done;
}

static int run_parent(const char* self)
{
	char dir[] = "/tmp/spawn-same-arch-XXXXXX";
	char thin[64], script[64], line[1200];
	cpu_type_t list[2];
	cpu_type_t affinity = -1;
	size_t size = sizeof(affinity);

	setvbuf(stdout, NULL, _IONBF, 0);
	if (mkdtemp(dir) == NULL)
		return 1;
	snprintf(thin, sizeof(thin), "%s/thin", dir);
	snprintf(script, sizeof(script), "%s/script", dir);

	check(spawn_program(self, "report", NULL, 0), ran(OWN_TYPE), "posix_spawn starts its own half");
	check(fork_and_exec(self), ran(OWN_TYPE), "exec starts its own half");

	// The interpreter of a script is a program like any other. Its argument is the script, so it gets no role and the
	// line has to say it.
	const int fd = open(script, O_WRONLY | O_CREAT | O_TRUNC, 0755);
	const int length = snprintf(line, sizeof(line), "#!%s report\n", self);
	if (fd < 0 || write(fd, line, length) != length || close(fd) != 0)
		return 1;
	check(spawn_program(script, "report", NULL, 0), ran(OWN_TYPE), "a script's interpreter starts its own half");

	// what the caller says comes first
	list[0] = OTHER_TYPE;
	check(spawn_program(self, "report", list, 1), ran(OTHER_TYPE), "a list with the other architecture starts that half");
	check(spawn_program(self, "spawn", list, 1), ran(OTHER_TYPE), "a program started from the other half has that half too");
	list[0] = OWN_TYPE;
	check(spawn_program(self, "report", list, 1), ran(OWN_TYPE), "a list with its own architecture starts its own half");
	list[0] = CPU_TYPE_ARM;
	check(spawn_program(self, "report", list, 1), 1000 + EBADARCH, "a list without a match fails with EBADARCH");

	// a program without the parent's half
	if (!write_half(self, OTHER_TYPE, thin))
		check(0, 1, "the other half is written to a file");
	check(spawn_program(thin, "report", NULL, 0), ran(OTHER_TYPE), "a program with the other architecture only starts");

	// the exec affinity is the process's own setting: none until it sets one, and then used
	check(sysctlbyname("sysctl.proc_exec_affinity", &affinity, &size, NULL, 0) == 0 ? affinity : -1, 0,
		"no exec affinity is set");
	affinity = OTHER_TYPE;
	check(sysctlbyname("sysctl.proc_exec_affinity", NULL, NULL, &affinity, sizeof(affinity)), 0, "the exec affinity is set");
	check(spawn_program(self, "report", NULL, 0), ran(OTHER_TYPE), "the exec affinity starts the other half");

	unlink(thin);
	unlink(script);
	rmdir(dir);
	return failures != 0;
}

int main(int argc, char** argv)
{
	char self[1024];
	uint32_t size = sizeof(self);
	const char* role = argc > 1 ? argv[1] : "";

	if (_NSGetExecutablePath(self, &size) != 0)
		return 1;
	if (strcmp(role, "report") == 0)
		return ran(OWN_TYPE);
	if (strcmp(role, "spawn") == 0)
		return spawn_program(self, "report", NULL, 0);
	if (strcmp(role, "parent") == 0)
		return run_parent(self);

	int result = 0;
	const cpu_type_t types[] = { CPU_TYPE_X86_64, CPU_TYPE_ARM64 };
	for (int i = 0; i < 2; i++) {
		if (spawn_program(self, "report", &types[i], 1) != ran(types[i])) {
			printf("SKIP: the %s half does not run here\n", types[i] == CPU_TYPE_ARM64 ? "arm64" : "x86_64");
			return SKIPPED;
		}
	}
	for (int i = 0; i < 2; i++) {
		if (spawn_program(self, "parent", &types[i], 1) != 0)
			result = 1;
	}
	printf("%s spawn-same-arch\n", result ? "FAIL" : "PASS");
	return result;
}
