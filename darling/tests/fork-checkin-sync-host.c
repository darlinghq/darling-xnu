// Regression test for sys_fork() parent/child check-in synchronization.
// Compiles production fork.c against a stand-in modeling darlingserver's
// per-process counting semaphore (_dtapeForkWaitSemaphore).
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <semaphore.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include <darling/emulation/xnu_syscall/bsd/impl/process/fork.h>
#include <darling/emulation/common/guarded/table.h>

struct shared_state {
	sem_t fork_wait_sem;
	volatile int child_mode[2], checked_in[2], child_fd_delta[2];
	volatile pid_t child_pid[2];
	volatile long fork_ms[2];
	volatile int baseline_fds, slot0_in_checkin, hold_slot0_fork, slot0_in_native_fork;
	volatile int fail_fork, fail_pipe2, last_pipe_wfd, native_fork_calls;
};

static struct shared_state* S;
static __thread int my_slot = -1;
void* _darling_libkernel_functions = (void*)1;
static int g_dummy_fd = -1;

static int count_open_fds(void) {
	int count = 0;
	for (int fd = 0; fd < 256; fd++)
		if (fcntl(fd, F_GETFD) >= 0) count++;
	return count;
}
static void sleep_ms(int ms) {
	struct timespec ts = { ms / 1000, (long)(ms % 1000) * 1000000L };
	while (nanosleep(&ts, &ts) == -1 && errno == EINTR) ;
}
static long elapsed_ms(struct timespec a, struct timespec b) {
	return (b.tv_sec - a.tv_sec) * 1000L + (b.tv_nsec - a.tv_nsec) / 1000000L;
}
static void on_sigusr1(int sig) { (void)sig; }

void ksyn_block_signals(unsigned long long* old) { *old = 0; }
void ksyn_restore_signals(const unsigned long long* old) { (void)old; }
void kqueue_prefork(void) {}
void kqueue_postfork(bool child) { (void)child; }
void kqueue_atfork(void) {}
void psynch_inproc_prefork(unsigned long long* s) { *s = 0; }
void psynch_inproc_postfork_parent(const unsigned long long* s) { (void)s; }
void psynch_inproc_postfork_child(const unsigned long long* s) { (void)s; }
void dserver_ring_postfork_child(void) {}
void dserver_ring_postfork_checkin(void) {}
void mach_sq_postfork_child(void) {}
void __darling_maxprot_after_fork(void) {}
void __darling_elf_postfork_child(void) {}
void guard_table_postfork_child(void) {}
int guard_table_add(int fd, guard_flags_t f, guard_entry_options_t* o) { (void)fd; (void)f; (void)o; return 0; }
void nofile_limit_postfork_child(void) {}
void bpf_device_postfork_child(void) {}
void workq_postfork_child(int tid) { (void)tid; }
void vchroot_icase_postfork_child(void) {}
void aio_postfork_child(void) {}
void os_fault_with_payload_postfork_child(void) {}
void __dserver_per_thread_socket_refresh(void) {}
int __dserver_per_thread_socket(void) { return g_dummy_fd; }
int __dserver_process_lifetime_pipe_refresh(void) { return -1; }
int __dserver_get_process_lifetime_pipe(void) { return -1; }
void __dserver_close_socket(int fd) { (void)fd; }
void __dserver_close_process_lifetime_pipe(int fd) { (void)fd; }
bool bsdthread_registered(void) { return false; }
void set_thread_handles(uintptr_t h) { (void)h; }
long sys_fchdir(int fd) { (void)fd; return 0; }
long sys_pthread_fchdir(int fd) { (void)fd; return 0; }
void __simple_printf(const char* fmt, ...) { (void)fmt; }
void __simple_abort(void) { _exit(98); }
int errno_linux_to_bsd(int err) { return err; }

long linux_syscall(long a1, long a2, long a3, long a4, long a5, long a6, int nr) {
	if (nr == SYS_pipe2 && S->fail_pipe2) return -S->fail_pipe2;
	long r = syscall(nr, a1, a2, a3, a4, a5, a6);
	if (r < 0) return -errno;
	if (nr == SYS_pipe2) S->last_pipe_wfd = ((int*)a1)[1];
	if (nr == SYS_fcntl && a1 == S->last_pipe_wfd) S->last_pipe_wfd = (int)r;
	return r;
}

int native_fork(void) {
	__sync_fetch_and_add(&S->native_fork_calls, 1);
	if (S->hold_slot0_fork && my_slot == 0) {
		S->slot0_in_native_fork = 1;
		__sync_synchronize();
		sleep_ms(40);
	}
	if (S->fail_fork) return -EAGAIN;
	int r = (int)fork();
	return r < 0 ? -errno : r;
}

int dserver_rpc_checkin(bool is_fork, int parent_pid, void* stack_hint, int lifetime_fd) {
	(void)is_fork; (void)parent_pid; (void)stack_hint; (void)lifetime_fd;
	int slot = my_slot, mode = S->child_mode[slot];
	if (slot == 0) { S->slot0_in_checkin = 1; __sync_synchronize(); }
	if (mode == 2) _exit(99);
	if (mode == 3) {
		char stray = 'Z';
		if (S->last_pipe_wfd >= 0) { (void)write(S->last_pipe_wfd, &stray, 1); }
		sleep_ms(80);
	} else if (mode == 1) sleep_ms(120);
	else if (mode == 4) sleep_ms(250);
	S->checked_in[slot] = 1;
	__sync_synchronize();
	sem_post(&S->fork_wait_sem);
	return 0;
}

int dserver_rpc_fork_wait_for_child(void) {
	struct timespec ts;
	clock_gettime(CLOCK_REALTIME, &ts);
	ts.tv_sec += 1;
	return sem_timedwait(&S->fork_wait_sem, &ts) == 0 ? 0 : -errno;
}

static void* fork_worker(void* arg) {
	int slot = (int)(uintptr_t)arg;
	struct timespec a, b;
	my_slot = slot;
	clock_gettime(CLOCK_MONOTONIC, &a);
	long r = sys_fork();
	if (r == 0) {
		S->child_fd_delta[slot] = count_open_fds() - S->baseline_fds;
		_exit(0);
	}
	clock_gettime(CLOCK_MONOTONIC, &b);
	S->child_pid[slot] = (pid_t)r;
	S->fork_ms[slot] = elapsed_ms(a, b);
	return (void*)(intptr_t)(r < 0 ? -1 : S->checked_in[slot]);
}

static int wait_child_clean(pid_t pid) {
	int status = 0;
	while (waitpid(pid, &status, 0) < 0 && errno == EINTR) ;
	return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}

static void wait_flag(volatile int* flag) {
	for (int i = 0; i < 500 && !*flag; i++) sleep_ms(1);
}

static void* signal_sender(void* arg) {
	pthread_t target = *(pthread_t*)arg;
	sleep_ms(30);
	pthread_kill(target, SIGUSR1);
	return NULL;
}

int main(void) {
	int fails = 0;
	struct sigaction sa = { .sa_handler = on_sigusr1 };
	sigaction(SIGUSR1, &sa, NULL);
	S = mmap(NULL, sizeof(*S), PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
	if (S == MAP_FAILED) { perror("mmap"); return 2; }
	S->last_pipe_wfd = -1;
	sem_init(&S->fork_wait_sem, 1, 0);
	g_dummy_fd = open("/dev/null", O_RDONLY | O_CLOEXEC);

	// 1. concurrent-fork-order + fork-fd-hygiene
	S->child_mode[0] = 1; S->checked_in[0] = 0; S->child_fd_delta[0] = -999;
	S->child_mode[1] = 0; S->checked_in[1] = 0; S->child_fd_delta[1] = -999;
	S->slot0_in_checkin = 0; S->child_pid[0] = S->child_pid[1] = 0;
	int fds_before = count_open_fds();
	S->baseline_fds = fds_before;
	pthread_t t0, t1;
	void *r0 = NULL, *r1 = NULL;
	pthread_create(&t0, NULL, fork_worker, (void*)0);
	wait_flag(&S->slot0_in_checkin);
	pthread_create(&t1, NULL, fork_worker, (void*)1);
	pthread_join(t0, &r0); pthread_join(t1, &r1);
	int ex0 = S->child_pid[0] > 0 ? wait_child_clean(S->child_pid[0]) : -1;
	int ex1 = S->child_pid[1] > 0 ? wait_child_clean(S->child_pid[1]) : -1;
	int ok1 = (r0 == (void*)1 && r1 == (void*)1 && ex0 == 0 && ex1 == 0);
	printf("%s concurrent-fork-order (slow=%ld fast=%ld ex=%d,%d)\n", ok1 ? "PASS" : "FAIL", (long)r0, (long)r1, ex0, ex1);
	if (!ok1) fails++;
	int fd_leak = (count_open_fds() != fds_before) || S->child_fd_delta[0] != 0 || S->child_fd_delta[1] != 0;
	printf("%s fork-fd-hygiene (parent_delta=%d c0=%d c1=%d)\n", fd_leak ? "FAIL" : "PASS",
		count_open_fds() - fds_before, S->child_fd_delta[0], S->child_fd_delta[1]);
	if (fd_leak) fails++;

	// 2. child-dies-before-checkin
	while (sem_trywait(&S->fork_wait_sem) == 0) ;
	S->child_mode[0] = 2; S->checked_in[0] = 0; my_slot = 0;
	struct timespec a, b;
	clock_gettime(CLOCK_MONOTONIC, &a);
	long p2 = sys_fork();
	if (p2 == 0) _exit(0);
	clock_gettime(CLOCK_MONOTONIC, &b);
	int ex2 = p2 > 0 ? wait_child_clean((pid_t)p2) : -1;
	long ms = elapsed_ms(a, b);
	int ok2 = (p2 > 0 && ms < 800 && ex2 == 99);
	printf("%s child-dies-before-checkin (pid=%ld waited=%ldms ex=%d)\n", ok2 ? "PASS" : "FAIL", p2, ms, ex2);
	if (!ok2) fails++;

	// 3. eintr-and-stray-write
	S->child_mode[0] = 3; S->checked_in[0] = 0; S->last_pipe_wfd = -1; my_slot = 0;
	pthread_t self = pthread_self(), sigt;
	pthread_create(&sigt, NULL, signal_sender, &self);
	long p3 = sys_fork();
	if (p3 == 0) _exit(0);
	int ci3 = S->checked_in[0];
	pthread_join(sigt, NULL);
	int ex3 = p3 > 0 ? wait_child_clean((pid_t)p3) : -1;
	int ok3 = (p3 > 0 && ci3 == 1 && ex3 == 0);
	printf("%s eintr-and-stray-write (pid=%ld checked_in=%d ex=%d)\n", ok3 ? "PASS" : "FAIL", p3, ci3, ex3);
	if (!ok3) fails++;

	// 4. fork-sync-lock-no-write-leak: t1 must not inherit t0's sync_pipe[1]
	S->child_mode[0] = 2; S->child_mode[1] = 4;
	S->hold_slot0_fork = 1; S->slot0_in_native_fork = 0;
	S->child_pid[0] = S->child_pid[1] = 0; S->fork_ms[0] = -1;
	pthread_create(&t0, NULL, fork_worker, (void*)0);
	wait_flag(&S->slot0_in_native_fork);
	pthread_create(&t1, NULL, fork_worker, (void*)1);
	pthread_join(t0, &r0); pthread_join(t1, &r1);
	S->hold_slot0_fork = 0;
	int lx0 = S->child_pid[0] > 0 ? wait_child_clean(S->child_pid[0]) : -1;
	int lx1 = S->child_pid[1] > 0 ? wait_child_clean(S->child_pid[1]) : -1;
	int ok4 = (S->fork_ms[0] >= 0 && S->fork_ms[0] < 150 && lx0 == 99 && lx1 == 0);
	printf("%s fork-sync-lock-no-write-leak (t0_ms=%ld ex=%d,%d)\n", ok4 ? "PASS" : "FAIL", S->fork_ms[0], lx0, lx1);
	if (!ok4) fails++;

	// 5. failed-fork-and-pipe2-no-leak
	fds_before = count_open_fds();
	S->fail_fork = 1;
	long pf = sys_fork();
	S->fail_fork = 0;
	int calls = S->native_fork_calls;
	S->fail_pipe2 = EMFILE;
	long pe1 = sys_fork();
	if (pe1 == 0) _exit(0);
	if (pe1 > 0) wait_child_clean((pid_t)pe1);
	S->fail_pipe2 = ENOMEM;
	long pe2 = sys_fork();
	if (pe2 == 0) _exit(0);
	if (pe2 > 0) wait_child_clean((pid_t)pe2);
	S->fail_pipe2 = 0;
	int ok5 = (pf == -EAGAIN && pe1 == -EAGAIN && pe2 == -ENOMEM && S->native_fork_calls == calls && count_open_fds() == fds_before);
	printf("%s failed-fork-and-pipe2-no-leak (pf=%ld pe1=%ld pe2=%ld calls_delta=%d fd_delta=%d)\n",
		ok5 ? "PASS" : "FAIL", pf, pe1, pe2, S->native_fork_calls - calls, count_open_fds() - fds_before);
	if (!ok5) fails++;

	printf("%s (%d failures)\n", fails ? "FAIL" : "OK", fails);
	return fails != 0;
}
