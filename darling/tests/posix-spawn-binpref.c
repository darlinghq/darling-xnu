// posix_spawn with architecture preferences (posix_spawnattr_setbinpref_np) and the exec affinity
// (sysctl.proc_exec_affinity), on a universal file made here.
//
// The contract (posix_spawnattr_setbinpref_np(3); the guidelines for universal binaries, appendix on Rosetta):
//  - the first architecture of the list that the universal file has is used;
//  - none of them in the file: the spawn fails with EBADARCH;
//  - CPU_TYPE_ANY in the list: the regular choice for what is left;
//  - the exec affinity names the architecture the programs this process starts prefer.
// Behaviour of a file that is not universal: macOS 26 starts it whatever the list says, Mac OS X 10.14 refuses a list
// that does not name its architecture with EBADARCH. Darling follows the former (the more permissive one).
// Black-box observation of 10.14.4 and 26.7.3 for the first three points (a universal i386 and x86_64 file).
//
// The test copies itself into a universal file with two architectures: its own, and PowerPC64, which no slice of this
// program is and no host runs. Build in Darling or cross-compile against the SDK (for the architecture to test):
//   clang -o posix-spawn-binpref darling/tests/posix-spawn-binpref.c
// Exits 0 on success, non-zero on failure. Started with the argument "child" it exits with 0.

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
#include <mach-o/loader.h>
#include <sys/stat.h>
#include <sys/sysctl.h>
#include <sys/wait.h>

extern char** environ;

static int failures;

static void check(bool ok, const char* what)
{
	if (!ok) {
		fprintf(stderr, "FAIL: %s (errno=%d: %s)\n", what, errno, strerror(errno));
		failures++;
	} else {
		printf("PASS: %s\n", what);
	}
}

static void put32(unsigned char* p, uint32_t v)
{
	p[0] = (unsigned char) (v >> 24);
	p[1] = (unsigned char) (v >> 16);
	p[2] = (unsigned char) (v >> 8);
	p[3] = (unsigned char) v;
}

// Writes dir/fat: this program as the slice of its own architecture, and a few zero bytes as a PowerPC64 slice
static bool make_fat(const char* self, const char* out, cpu_type_t* own_type)
{
	struct mach_header mh;
	struct stat st;
	int in = open(self, O_RDONLY);
	int fd;
	unsigned char head[4096] = { 0 };
	unsigned char* body;
	const uint32_t offset = 4096;
	uint32_t size, second;

	if (in < 0 || fstat(in, &st) != 0 || read(in, &mh, sizeof(mh)) != sizeof(mh))
		return false;
	if (mh.magic != MH_MAGIC && mh.magic != MH_MAGIC_64)
		return false;
	size = (uint32_t) st.st_size;
	second = offset + ((size + 4095) & ~4095u);
	*own_type = mh.cputype;

	put32(head, 0xcafebabe);
	put32(head + 4, 2);
	put32(head + 8, (uint32_t) mh.cputype);
	put32(head + 12, (uint32_t) mh.cpusubtype & ~CPU_SUBTYPE_MASK);
	put32(head + 16, offset);
	put32(head + 20, size);
	put32(head + 24, 12);
	put32(head + 28, (uint32_t) CPU_TYPE_POWERPC64);
	put32(head + 32, 0);
	put32(head + 36, second);
	put32(head + 40, 16);
	put32(head + 44, 12);

	body = malloc(size);
	if (body == NULL || lseek(in, 0, SEEK_SET) != 0 || read(in, body, size) != (ssize_t) size)
		return false;
	close(in);

	fd = open(out, O_WRONLY | O_CREAT | O_TRUNC, 0755);
	if (fd < 0)
		return false;
	if (write(fd, head, sizeof(head)) != sizeof(head) || write(fd, body, size) != (ssize_t) size)
		return false;
	if (lseek(fd, second + 16 - 1, SEEK_SET) < 0 || write(fd, "", 1) != 1)
		return false;
	free(body);
	return close(fd) == 0;
}

// Starts path with the list (nothing if count is 0) and returns the error number of posix_spawn(), or, if the child
// started, 1000 + its exit status
static int spawn_with(const char* path, const cpu_type_t* list, size_t count, short flags)
{
	posix_spawnattr_t attr;
	char* args[] = { (char*) path, (char*) "child", NULL };
	size_t used = 0;
	pid_t pid;
	int status = 0, rc;

	posix_spawnattr_init(&attr);
	if (flags)
		posix_spawnattr_setflags(&attr, flags);
	if (count > 0 && (posix_spawnattr_setbinpref_np(&attr, count, (cpu_type_t*) list, &used) != 0 || used != count))
		return -1;
	rc = posix_spawn(&pid, path, NULL, &attr, args, environ);
	posix_spawnattr_destroy(&attr);
	if (rc != 0)
		return rc;
	if (waitpid(pid, &status, 0) != pid)
		return -2;
	return 1000 + (WIFEXITED(status) ? WEXITSTATUS(status) : 255);
}

int main(int argc, char** argv)
{
	char dir[] = "/tmp/binpref-XXXXXX";
	char fat[64 + sizeof(dir)];
	cpu_type_t own, list[4], old;
	size_t size;
	int rc;

	if (argc > 1 && strcmp(argv[1], "child") == 0)
		return 0;

	if (mkdtemp(dir) == NULL) {
		perror("mkdtemp");
		return 2;
	}
	snprintf(fat, sizeof(fat), "%s/fat", dir);
	check(make_fat(argv[0], fat, &own), "a universal file of this program and a PowerPC64 slice is made");
	if (failures)
		return 1;

	// no list: the regular choice
	check(spawn_with(fat, NULL, 0, 0) == 1000, "no preferences start the program");

	// the architecture of the program is in the list
	list[0] = own;
	check(spawn_with(fat, list, 1, 0) == 1000, "a list with the architecture of the file starts it");
	list[0] = CPU_TYPE_ARM;
	list[1] = own;
	check(spawn_with(fat, list, 2, 0) == 1000, "an entry the file lacks is skipped, the next one is used");

	// none of the list is in the file
	list[0] = CPU_TYPE_ARM;
	check(spawn_with(fat, list, 1, 0) == EBADARCH, "a list without a match fails with EBADARCH");
	list[0] = CPU_TYPE_ARM;
	list[1] = CPU_TYPE_POWERPC;
	check(spawn_with(fat, list, 2, 0) == EBADARCH, "a list of several entries without a match fails with EBADARCH");

	// CPU_TYPE_ANY leaves the choice to the regular order
	list[0] = CPU_TYPE_ARM;
	list[1] = CPU_TYPE_ANY;
	check(spawn_with(fat, list, 2, 0) == 1000, "CPU_TYPE_ANY behind the unmatched entries starts the regular choice");
	list[0] = CPU_TYPE_ANY;
	check(spawn_with(fat, list, 1, 0) == 1000, "CPU_TYPE_ANY alone starts the regular choice");

	// POSIX_SPAWN_SETEXEC: the failure comes back to the caller, which is still there
	list[0] = CPU_TYPE_ARM;
	check(spawn_with(fat, list, 1, POSIX_SPAWN_SETEXEC) == EBADARCH, "with POSIX_SPAWN_SETEXEC the failure is EBADARCH too");

	// a file that is not universal is started whatever the list says
	list[0] = CPU_TYPE_ARM;
	check(spawn_with(argv[0], list, 1, 0) == 1000, "a file that is not universal ignores the list");

	// the exec affinity
	size = sizeof(old);
	rc = sysctlbyname("sysctl.proc_exec_affinity", &old, &size, NULL, 0);
	check(rc == 0 && size == sizeof(old) && old == 0, "the exec affinity of a new process is none");
	list[0] = CPU_TYPE_ARM;
	rc = sysctlbyname("sysctl.proc_exec_affinity", &old, &size, list, sizeof(cpu_type_t));
	check(rc == 0 && old == 0, "the exec affinity is set and the old value is returned");
	rc = sysctlbyname("sysctl.proc_exec_affinity", &old, &size, NULL, 0);
	check(rc == 0 && old == CPU_TYPE_ARM, "the exec affinity is read back");
	// an affinity the file does not have is a preference, not a requirement
	check(spawn_with(fat, NULL, 0, 0) == 1000, "a universal file without the architecture of the affinity still starts");
	list[0] = own;
	check(spawn_with(fat, list, 1, 0) == 1000, "an explicit list is used over the affinity");
	rc = sysctlbyname("sysctl.proc_exec_affinity", NULL, NULL, list, 1);
	check(rc == -1 && errno == EINVAL, "a value of the wrong size is refused");
	list[0] = 0;
	rc = sysctlbyname("sysctl.proc_exec_affinity", &old, &size, list, sizeof(cpu_type_t));
	check(rc == 0 && old == CPU_TYPE_ARM, "the exec affinity is cleared");

	unlink(fat);
	rmdir(dir);

	if (failures) {
		printf("%d check(s) failed\n", failures);
		return 1;
	}
	printf("PASS, 0 failures\n");
	return 0;
}
