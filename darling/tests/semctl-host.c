// Runs the production semctl handler against the host kernel. The caller's buffer is
// declared here, independently of the emulation headers, so that older trees build too.
#define _GNU_SOURCE
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <unistd.h>
#include <time.h>
#include <signal.h>
#include <sys/mman.h>
#include <sys/sem.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <darling/emulation/xnu_syscall/bsd/impl/sysv_sem/semctl.h>

// Darwin's command numbers, and its struct semid_ds on LP64
enum { D_RMID, D_SET, D_STAT, D_GETNCNT, D_GETPID, D_GETVAL, D_GETALL, D_GETZCNT, D_SETVAL, D_SETALL };

#pragma pack(push, 4)
struct darwin_semid_ds {
	struct { uint32_t uid, gid, cuid, cgid; uint16_t mode, seq; int32_t key; } perm;
	int32_t base;
	uint16_t nsems;
	int64_t otime;
	int32_t pad1;
	int64_t ctim;
	int32_t pad2[5];
};
#pragma pack(pop)

long linux_syscall(long a1, long a2, long a3, long a4, long a5, long a6, int nr)
{
	long ret = syscall(nr, a1, a2, a3, a4, a5, a6);
	return ret == -1 ? -errno : ret;
}

// EINVAL, EACCES and EFAULT have the same numbers on both sides
int errno_linux_to_bsd(int err) { return err; }

static int failures;

static void check(const char* name, long got, long want)
{
	printf("%s: %s (got %ld, want %ld)\n", got == want ? "PASS" : "FAIL", name, got, want);
	failures += got != want;
}

static long call(int id, int num, int cmd, void* p)
{
	union xnu_semun arg = {0};
	arg.buf = p;
	return sys_semctl(id, num, cmd, arg);
}

static int run(int id)
{
	struct { struct darwin_semid_ds ds; unsigned char after[256]; } out;
	struct semid_ds host;
	union xnu_semun val = {0};
	unsigned short set[3] = {4, 5, 6}, got[3] = {0};
	struct sembuf op = {0, -1, IPC_NOWAIT};
	long changed = 0;

	check("SETALL", call(id, 0, D_SETALL, set), 0);
	check("GETALL", call(id, 0, D_GETALL, got), 0);
	check("GETALL values", memcmp(set, got, sizeof(set)), 0);
	val.val = 9;
	check("SETVAL", sys_semctl(id, 1, D_SETVAL, val), 0);
	check("GETVAL", call(id, 1, D_GETVAL, NULL), 9);
	check("semop", semop(id, &op, 1), 0);

	memset(&out, 0xa5, sizeof(out));
	check("IPC_STAT", call(id, 0, D_STAT, &out.ds), 0);
	for (size_t i = 0; i < sizeof(out.after); i++)
		changed += out.after[i] != 0xa5;
	check("bytes written past the buffer", changed, 0);
	check("host IPC_STAT", semctl(id, 0, IPC_STAT, &host), 0);
	check("uid", out.ds.perm.uid, geteuid());
	check("cuid", out.ds.perm.cuid, host.sem_perm.cuid);
	check("_seq", out.ds.perm.seq, host.sem_perm.__seq);
	check("_key", out.ds.perm.key, host.sem_perm.__key);
	check("cgid", out.ds.perm.cgid, getegid());
	check("mode", out.ds.perm.mode & 0777, 0600);
	check("nsems", out.ds.nsems, 3);
	check("otime is recent", labs(time(NULL) - out.ds.otime) < 60, 1);
	check("ctime is recent", labs(time(NULL) - out.ds.ctim) < 60, 1);

	struct darwin_semid_ds want = { .perm = { .uid = geteuid(), .gid = getegid(), .mode = 0640 } };
	struct darwin_semid_ds in = want;
	check("IPC_SET", call(id, 0, D_SET, &in), 0);
	check("IPC_SET leaves the buffer alone", memcmp(&in, &want, sizeof(in)), 0);
	memset(&out, 0, sizeof(out));
	check("IPC_STAT after IPC_SET", call(id, 0, D_STAT, &out.ds), 0);
	check("new mode", out.ds.perm.mode & 0777, 0640);
	check("uid kept", out.ds.perm.uid, geteuid());
	check("gid kept", out.ds.perm.gid, getegid());

	void* bad = mmap(NULL, getpagesize(), PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	int cmds[] = { D_STAT, D_SET, D_GETALL, D_SETALL };
	for (int i = 0; i < 4; i++) {
		check("NULL buffer", call(id, 0, cmds[i], NULL), -EFAULT);
		check("bad buffer", call(id, 0, cmds[i], bad), -EFAULT);
	}

	check("IPC_RMID", call(id, 0, D_RMID, NULL), 0);
	return failures != 0;
}

// Creates a set whose key and sequence number are both nonzero, so that losing either
// shows. The kernel raises the sequence number when its index allocator wraps around.
static int create_set(void)
{
	unsigned int key = 0x5e000000 | getpid();

	for (int i = 0; i < 100000; i++, key += 0x400000) {
		struct semid_ds host;
		int id = semget(key, 3, IPC_CREAT | IPC_EXCL | 0600);
		if (id < 0 && errno == EEXIST)
			continue;
		if (id < 0)
			return -1;
		int failed = semctl(id, 0, IPC_STAT, &host);
		if (!failed && host.sem_perm.__seq != 0)
			return id;
		semctl(id, 0, IPC_RMID);
		if (failed)
			return -1;
	}
	return -1;
}

int main(void)
{
	// ignored from before the set exists until it is removed
	signal(SIGINT, SIG_IGN);
	signal(SIGTERM, SIG_IGN);

	// the only set left behind by create_set, removed here by id even if run() dies
	int id = create_set();
	int status = 0;

	if (id < 0) {
		perror("semget");
		return 2;
	}
	pid_t child = fork();
	if (child == 0) {
		signal(SIGINT, SIG_DFL);
		signal(SIGTERM, SIG_DFL);
		exit(run(id));
	}
	if (child > 0)
		waitpid(child, &status, 0);
	semctl(id, 0, IPC_RMID);
	return child < 0 || !WIFEXITED(status) || WEXITSTATUS(status) != 0;
}
