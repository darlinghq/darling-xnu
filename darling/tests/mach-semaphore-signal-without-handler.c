// Only a signal that runs a handler ends a Mach semaphore wait, as observed on
// macOS (XNU's psignal_internal() aborts the thread's wait only for a signal it
// delivers to a handler):
// - a signal the thread ignores (SIG_IGN), one whose default action is to
//   ignore it (SIGWINCH), and SIGCONT leave semaphore_timedwait() waiting: it
//   returns KERN_SUCCESS once the semaphore is signaled;
// - a signal with a handler still ends the wait with KERN_ABORTED;
// - semaphore_wait_signal() of a thread that another thread suspends and
//   resumes over and over neither fails nor loses the semaphore it signals.
#include <mach/mach.h>
#include <mach/semaphore.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/time.h>
#include <unistd.h>

static int failures;
#define CHECK(c, ...) do { if (!(c)) { printf("FAIL line %d: %s: ", __LINE__, #c); printf(__VA_ARGS__); printf("\n"); failures++; } } while (0)

static double now(void)
{
	struct timeval tv;
	gettimeofday(&tv, NULL);
	return tv.tv_sec + tv.tv_usec / 1e6;
}

struct waiter {
	semaphore_t semaphore;
	pthread_t pthread;
	volatile mach_port_t thread;
	kern_return_t result;
	double elapsed;
};

static void *wait_thread(void *arg)
{
	struct waiter *w = arg;
	w->thread = mach_thread_self();
	double start = now();
	w->result = semaphore_timedwait(w->semaphore, (mach_timespec_t){ 3, 0 });
	w->elapsed = now() - start;
	return NULL;
}

static void start_waiter(struct waiter *w)
{
	memset(w, 0, sizeof(*w));
	semaphore_create(mach_task_self(), &w->semaphore, SYNC_POLICY_FIFO, 0);
	pthread_create(&w->pthread, NULL, wait_thread, w);
	while (!w->thread)
		usleep(1000);
	usleep(200000); // let it block in the wait
}

static void finish_waiter(struct waiter *w)
{
	pthread_join(w->pthread, NULL);
	mach_port_deallocate(mach_task_self(), w->thread);
	semaphore_destroy(mach_task_self(), w->semaphore);
}

// sends `sig` to a waiting thread, signals the semaphore half a second later and checks that the wait succeeded then
static void check_signal_keeps_waiting(int sig, const char *what)
{
	struct waiter w;
	start_waiter(&w);
	pthread_kill(w.pthread, sig);
	usleep(500000);
	semaphore_signal(w.semaphore);
	finish_waiter(&w);
	CHECK(w.result == KERN_SUCCESS, "wait with %s returned %d", what, w.result);
	CHECK(w.elapsed > 0.6 && w.elapsed < 2.5, "wait with %s ended after %.2fs", what, w.elapsed);
}

static void handler(int sig)
{
}

#define ROUNDS 300

struct ping_pong {
	semaphore_t ping, pong;
	volatile mach_port_t thread;
	volatile int done;
	int failed_waits;
	kern_return_t first_failure;
};

static void *ping_thread(void *arg)
{
	struct ping_pong *p = arg;
	p->thread = mach_thread_self();
	for (int i = 0; i < ROUNDS; i++) {
		// signals `pong`, then waits for `ping`
		kern_return_t kr = semaphore_timedwait_signal(p->ping, p->pong, (mach_timespec_t){ 5, 0 });
		if (kr != KERN_SUCCESS) {
			if (!p->failed_waits++)
				p->first_failure = kr;
		}
	}
	return NULL;
}

static void *suspend_thread(void *arg)
{
	struct ping_pong *p = arg;
	while (!p->done) {
		if (thread_suspend(p->thread) != KERN_SUCCESS)
			break;
#if defined(__x86_64__)
		x86_thread_state64_t state;
		mach_msg_type_number_t count = x86_THREAD_STATE64_COUNT;
		thread_get_state(p->thread, x86_THREAD_STATE64, (thread_state_t) &state, &count);
#elif defined(__arm64__)
		arm_thread_state64_t state;
		mach_msg_type_number_t count = ARM_THREAD_STATE64_COUNT;
		thread_get_state(p->thread, ARM_THREAD_STATE64, (thread_state_t) &state, &count);
#endif
		thread_resume(p->thread);
		usleep(500);
	}
	return NULL;
}

int main(void)
{
	struct sigaction sa;
	memset(&sa, 0, sizeof(sa));

	sa.sa_handler = SIG_IGN;
	sigaction(SIGUSR1, &sa, NULL);
	check_signal_keeps_waiting(SIGUSR1, "an ignored signal");

	sa.sa_handler = SIG_DFL;
	sigaction(SIGWINCH, &sa, NULL);
	check_signal_keeps_waiting(SIGWINCH, "a signal ignored by default");

	sigaction(SIGCONT, &sa, NULL);
	check_signal_keeps_waiting(SIGCONT, "SIGCONT");

	// a handler still ends the wait
	struct waiter w;
	sa.sa_handler = handler;
	sigaction(SIGUSR2, &sa, NULL);
	start_waiter(&w);
	pthread_kill(w.pthread, SIGUSR2);
	finish_waiter(&w);
	CHECK(w.result == KERN_ABORTED, "wait with a handled signal returned %d", w.result);
	CHECK(w.elapsed < 1.0, "wait with a handled signal ended after %.2fs", w.elapsed);

	// a wait-and-signal that is suspended over and over
	struct ping_pong p;
	memset(&p, 0, sizeof(p));
	semaphore_create(mach_task_self(), &p.ping, SYNC_POLICY_FIFO, 0);
	semaphore_create(mach_task_self(), &p.pong, SYNC_POLICY_FIFO, 0);
	pthread_t pinger, suspender;
	pthread_create(&pinger, NULL, ping_thread, &p);
	while (!p.thread)
		usleep(1000);
	pthread_create(&suspender, NULL, suspend_thread, &p);
	int lost = 0;
	for (int i = 0; i < ROUNDS; i++) {
		if (semaphore_timedwait(p.pong, (mach_timespec_t){ 5, 0 }) != KERN_SUCCESS) {
			lost++;
			break;
		}
		semaphore_signal(p.ping);
	}
	p.done = 1;
	pthread_join(suspender, NULL);
	if (lost) {
		// let the thread finish its remaining rounds
		for (int i = 0; i < ROUNDS; i++)
			semaphore_signal(p.ping);
	}
	pthread_join(pinger, NULL);
	CHECK(p.failed_waits == 0, "%d of %d suspended wait-and-signal calls failed, the first with %d",
		p.failed_waits, ROUNDS, p.first_failure);
	CHECK(lost == 0, "a suspended wait-and-signal call did not signal its semaphore");
	mach_port_deallocate(mach_task_self(), p.thread);
	semaphore_destroy(mach_task_self(), p.ping);
	semaphore_destroy(mach_task_self(), p.pong);

	printf(failures ? "FAILED\n" : "PASSED\n");
	return failures != 0;
}
