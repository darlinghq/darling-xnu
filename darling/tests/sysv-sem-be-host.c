// Runs the production semop and semctl handlers with simulated big-endian
// scalar payloads against the real host kernel.
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <errno.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/sem.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include <darling/emulation/xnu_syscall/bsd/impl/sysv_sem/semctl.h>
#include <darling/emulation/xnu_syscall/bsd/impl/sysv_sem/semop.h>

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

#define DARLING_EAGAIN 35

int errno_linux_to_bsd(int err) { return err == -EAGAIN ? -DARLING_EAGAIN : err; }

static int failures;
static volatile sig_atomic_t alarmed;

static void on_alarm(int sig)
{
	(void)sig;
	alarmed = 1;
}

static void check(const char *name, long got, long want)
{
	printf("%s: %s (got %ld, want %ld)\n", got == want ? "PASS" : "FAIL", name, got, want);
	failures += got != want;
}

static struct sembuf be_op(unsigned short num, short op, short flg)
{
	struct sembuf s;
	s.sem_num = htons(num);
	s.sem_op = (short)htons((unsigned short)op);
	s.sem_flg = (short)htons((unsigned short)flg);
	return s;
}

static long call_ctl(int id, int num, int cmd, void *p)
{
	union xnu_semun arg = {0};
	arg.buf = p;
	return sys_semctl(id, num, cmd, arg);
}

static void test_semop(int id, long page_size)
{
	unsigned short init[3] = { 0, 0, 0 };
	check("semop host SETALL", semctl(id, 0, SETALL, init), 0);

	struct sembuf ops[3] = {
		be_op(0, 1, 0),
		be_op(1, 257, 0),
		be_op(2, 10, 0),
	};
	check("semop add on sems 0,1,2", sys_semop(id, ops, 3), 0);
	check("semop getval 0", semctl(id, 0, GETVAL), 1);
	check("semop getval 1", semctl(id, 1, GETVAL), 257);
	check("semop getval 2", semctl(id, 2, GETVAL), 10);

	struct sembuf sub_ops[2] = {
		be_op(0, -1, 0),
		be_op(1, -257, 0),
	};
	check("semop sub on sems 0,1", sys_semop(id, sub_ops, 2), 0);
	check("semop after sub getval 0", semctl(id, 0, GETVAL), 0);
	check("semop after sub getval 1", semctl(id, 1, GETVAL), 0);

	struct sembuf zop = be_op(0, 0, IPC_NOWAIT);
	check("semop wait-for-zero success", sys_semop(id, &zop, 1), 0);

	struct sembuf block_op = be_op(0, -1, IPC_NOWAIT);
	struct sigaction sa, old_sa;
	memset(&sa, 0, sizeof(sa));
	sa.sa_handler = on_alarm;
	sigaction(SIGALRM, &sa, &old_sa);
	alarmed = 0;
	alarm(2);
	long nowait_rc = sys_semop(id, &block_op, 1);
	alarm(0);
	sigaction(SIGALRM, &old_sa, NULL);
	check("semop IPC_NOWAIT did not alarm", alarmed, 0);
	check("semop IPC_NOWAIT returns Darwin -EAGAIN", nowait_rc, -DARLING_EAGAIN);

	pid_t undo_pid = fork();
	if (undo_pid == 0) {
		struct sembuf uop = be_op(2, 5, SEM_UNDO);
		long urc = sys_semop(id, &uop, 1);
		_exit(urc == 0 && semctl(id, 2, GETVAL) == 15 ? 0 : 1);
	}
	int status = 0;
	int undo_ok = undo_pid > 0 && waitpid(undo_pid, &status, 0) == undo_pid
		&& WIFEXITED(status) && WEXITSTATUS(status) == 0;
	check("semop SEM_UNDO child ok", undo_ok, 1);
	check("semop SEM_UNDO reverted on exit", semctl(id, 2, GETVAL), 10);

	struct sembuf *ro_ops = mmap(NULL, (size_t)page_size, PROT_READ | PROT_WRITE,
		MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	if (ro_ops != MAP_FAILED) {
		struct sembuf orig = be_op(0, 3, 0);
		ro_ops[0] = orig;
		check("semop PROT_READ mprotect", mprotect(ro_ops, (size_t)page_size, PROT_READ), 0);
		check("semop PROT_READ call", sys_semop(id, ro_ops, 1), 0);
		check("semop PROT_READ buffer unchanged", memcmp(&ro_ops[0], &orig, sizeof(orig)), 0);
		check("semop PROT_READ getval 0", semctl(id, 0, GETVAL), 3);
		munmap(ro_ops, (size_t)page_size);
	} else {
		check("semop PROT_READ mmap", 0, 1);
	}

	struct sembuf big_ops[100];
	for (int i = 0; i < 100; i++)
		big_ops[i] = be_op(0, 1, 0);
	check("semop nsops=100 heap path", sys_semop(id, big_ops, 100), 0);
	check("semop nsops=100 getval 0", semctl(id, 0, GETVAL), 103);

	check("semop nsops=0 returns -EINVAL", sys_semop(id, ops, 0), -EINVAL);
	check("semop semid=-1 returns -EINVAL", sys_semop(-1, ops, 1), -EINVAL);
	check("semop nsops=0x2aaaaaab returns -E2BIG", sys_semop(id, ops, 0x2aaaaaab), -E2BIG);
	check("semop NULL sops returns -EFAULT", sys_semop(id, NULL, 1), -EFAULT);

	void *bad = mmap(NULL, (size_t)page_size, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	if (bad != MAP_FAILED) {
		struct seminfo info;
		memset(&info, 0, sizeof(info));
		check("semop PROT_NONE returns -EFAULT", sys_semop(id, bad, 1), -EFAULT);
		if (semctl(0, 0, IPC_INFO, &info) >= 0 && info.semopm > 0 && info.semopm < 0x7fffffff)
			check("semop semopm+1 PROT_NONE returns -E2BIG", sys_semop(id, bad, info.semopm + 1), -E2BIG);
		munmap(bad, (size_t)page_size);
	} else {
		check("semop PROT_NONE mmap", 0, 1);
	}

	unsigned char *span = mmap(NULL, (size_t)page_size * 2, PROT_READ | PROT_WRITE,
		MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	if (span != MAP_FAILED) {
		mprotect(span + page_size, (size_t)page_size, PROT_NONE);
		struct sembuf *partial = (struct sembuf *)(span + page_size - sizeof(struct sembuf));
		partial[0] = be_op(0, 1, 0);
		check("semop partial page returns -EFAULT", sys_semop(id, partial, 2), -EFAULT);
		munmap(span, (size_t)page_size * 2);
	} else {
		check("semop partial page mmap", 0, 1);
	}
}

static void test_semctl_arrays(int id_vals, int id_big, int id_wo, int id_ro, long page_size)
{
	unsigned short want[6] = { 0, 1, 128, 256, 0x1234, 32767 };
	unsigned short be_set[6], be_got[6];
	for (int i = 0; i < 6; i++)
		be_set[i] = htons(want[i]);
	memset(be_got, 0, sizeof(be_got));

	check("semctl SETALL BE", call_ctl(id_vals, 0, D_SETALL, be_set), 0);
	for (int i = 0; i < 6; i++) {
		char name[48];
		snprintf(name, sizeof(name), "semctl SETALL host GETVAL[%d]", i);
		check(name, semctl(id_vals, i, GETVAL), want[i]);
	}
	check("semctl GETALL BE", call_ctl(id_vals, 0, D_GETALL, be_got), 0);
	int match = 1;
	for (int i = 0; i < 6; i++) {
		if (ntohs(be_got[i]) != want[i])
			match = 0;
	}
	check("semctl GETALL BE values match", match, 1);

	unsigned short bad_range[6] = { 0, 0, 0, 0, 0, htons(32768) };
	check("semctl SETALL 32768 returns -ERANGE", call_ctl(id_vals, 0, D_SETALL, bad_range), -ERANGE);

	unsigned short big_set[100], big_got[100];
	for (int i = 0; i < 100; i++)
		big_set[i] = htons((unsigned short)(i * 13 + 7));
	memset(big_got, 0, sizeof(big_got));
	check("semctl SETALL nsems=100 heap", call_ctl(id_big, 0, D_SETALL, big_set), 0);
	check("semctl GETALL nsems=100 heap", call_ctl(id_big, 0, D_GETALL, big_got), 0);
	check("semctl nsems=100 values match", memcmp(big_set, big_got, sizeof(big_set)), 0);

	unsigned short wo_set[3] = { htons(12), htons(345), htons(6789) };
	unsigned short wo_got[3] = { 0, 0, 0 };
	check("semctl write-only GETALL returns -EACCES", call_ctl(id_wo, 0, D_GETALL, wo_got), -EACCES);
	check("semctl write-only SETALL NULL returns -EFAULT", call_ctl(id_wo, 0, D_SETALL, NULL), -EFAULT);
	check("semctl write-only SETALL succeeds", call_ctl(id_wo, 0, D_SETALL, wo_set), 0);
	struct semid_ds host_ds;
	memset(&host_ds, 0, sizeof(host_ds));
	host_ds.sem_perm.uid = geteuid();
	host_ds.sem_perm.gid = getegid();
	host_ds.sem_perm.mode = 0600;
	check("semctl write-only host IPC_SET 0600", semctl(id_wo, 0, IPC_SET, &host_ds), 0);
	check("semctl write-only val[0]", semctl(id_wo, 0, GETVAL), 12);
	check("semctl write-only val[1]", semctl(id_wo, 1, GETVAL), 345);
	check("semctl write-only val[2]", semctl(id_wo, 2, GETVAL), 6789);

	unsigned short ro_set[3] = { htons(1), htons(2), htons(3) };
	check("semctl read-only SETALL valid returns -EACCES", call_ctl(id_ro, 0, D_SETALL, ro_set), -EACCES);
	check("semctl read-only SETALL NULL returns -EFAULT", call_ctl(id_ro, 0, D_SETALL, NULL), -EFAULT);

	void *bad = mmap(NULL, (size_t)page_size, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	void *ro_page = mmap(NULL, (size_t)page_size, PROT_READ, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	unsigned char *span = mmap(NULL, (size_t)page_size * 2, PROT_READ | PROT_WRITE,
		MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	if (span != MAP_FAILED)
		mprotect(span + page_size, (size_t)page_size, PROT_NONE);
	unsigned short *partial = span != MAP_FAILED
		? (unsigned short *)(span + page_size - sizeof(unsigned short)) : NULL;

	if (ro_page != MAP_FAILED) {
		check("semctl GETALL PROT_READ returns -EFAULT", call_ctl(id_vals, 0, D_GETALL, ro_page), -EFAULT);
		munmap(ro_page, (size_t)page_size);
	} else {
		check("semctl GETALL PROT_READ mmap", 0, 1);
	}

	int cmds[2] = { D_GETALL, D_SETALL };
	const char *names[2] = { "GETALL", "SETALL" };
	for (int i = 0; i < 2; i++) {
		char lbl[64];
		snprintf(lbl, sizeof(lbl), "semctl %s NULL returns -EFAULT", names[i]);
		check(lbl, call_ctl(id_vals, 0, cmds[i], NULL), -EFAULT);
		if (bad != MAP_FAILED) {
			snprintf(lbl, sizeof(lbl), "semctl %s PROT_NONE returns -EFAULT", names[i]);
			check(lbl, call_ctl(id_vals, 0, cmds[i], bad), -EFAULT);
		} else {
			check("semctl PROT_NONE mmap", 0, 1);
		}
		if (partial != NULL) {
			snprintf(lbl, sizeof(lbl), "semctl %s partial page returns -EFAULT", names[i]);
			check(lbl, call_ctl(id_vals, 0, cmds[i], partial), -EFAULT);
		}
		snprintf(lbl, sizeof(lbl), "semctl %s invalid semid returns -EINVAL", names[i]);
		check(lbl, call_ctl(-1, 0, cmds[i], be_got), -EINVAL);
	}
	if (bad != MAP_FAILED)
		munmap(bad, (size_t)page_size);
	if (span != MAP_FAILED)
		munmap(span, (size_t)page_size * 2);
}

static void test_semctl_misc(int id_main, int id_rmid)
{
	union xnu_semun val = {0};
	val.val = 42;
	check("semctl SETVAL", sys_semctl(id_main, 1, D_SETVAL, val), 0);
	check("semctl GETVAL", call_ctl(id_main, 1, D_GETVAL, NULL), 42);

	struct darwin_semid_ds ds = {0};
	check("semctl IPC_STAT", call_ctl(id_main, 0, D_STAT, &ds), 0);
	check("semctl IPC_STAT nsems", ds.nsems, 3);
	check("semctl IPC_STAT mode", ds.perm.mode & 0777, 0600);

	struct darwin_semid_ds set_ds = { .perm = { .uid = geteuid(), .gid = getegid(), .mode = 0640 } };
	check("semctl IPC_SET", call_ctl(id_main, 0, D_SET, &set_ds), 0);
	memset(&ds, 0, sizeof(ds));
	check("semctl IPC_STAT after IPC_SET", call_ctl(id_main, 0, D_STAT, &ds), 0);
	check("semctl new mode", ds.perm.mode & 0777, 0640);

	check("semctl IPC_RMID", call_ctl(id_rmid, 0, D_RMID, NULL), 0);
}

int main(void)
{
	signal(SIGINT, SIG_IGN);
	signal(SIGTERM, SIG_IGN);

	long page_size = sysconf(_SC_PAGESIZE);
	int ids[6];
	ids[0] = semget(IPC_PRIVATE, 3, IPC_CREAT | 0600);
	ids[1] = semget(IPC_PRIVATE, 6, IPC_CREAT | 0600);
	ids[2] = semget(IPC_PRIVATE, 100, IPC_CREAT | 0600);
	ids[3] = semget(IPC_PRIVATE, 3, IPC_CREAT | 0200);
	ids[4] = semget(IPC_PRIVATE, 3, IPC_CREAT | 0400);
	ids[5] = semget(IPC_PRIVATE, 1, IPC_CREAT | 0600);

	for (int i = 0; i < 6; i++) {
		if (ids[i] < 0) {
			perror("semget");
			for (int j = 0; j < 6; j++) {
				if (ids[j] >= 0)
					semctl(ids[j], 0, IPC_RMID);
			}
			return 2;
		}
	}

	int status = 0;
	pid_t child = fork();
	if (child == 0) {
		signal(SIGINT, SIG_DFL);
		signal(SIGTERM, SIG_DFL);
		test_semop(ids[0], page_size);
		test_semctl_arrays(ids[1], ids[2], ids[3], ids[4], page_size);
		test_semctl_misc(ids[0], ids[5]);
		exit(failures != 0);
	}
	if (child > 0)
		waitpid(child, &status, 0);

	for (int i = 0; i < 6; i++)
		semctl(ids[i], 0, IPC_RMID);

	return child < 0 || !WIFEXITED(status) || WEXITSTATUS(status) != 0;
}
