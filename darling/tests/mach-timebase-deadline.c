// Mach time on an arm64 guest counts 24 MHz ticks (timebase 125/3), as on an arm64 Mac, and every
// deadline given in those ticks must be reached after the time asked for. The Swift runtime
// hard-codes the timebase to turn a deadline in nanoseconds into a dispatch_time_t.
#include <dispatch/dispatch.h>
#include <mach/mach.h>
#include <mach/mach_time.h>
#include <stdint.h>
#include <stdio.h>
#include <time.h>

// private mk_timer calls (<mach/mk_timer.h>), the ones CFRunLoop timers use
extern mach_port_name_t mk_timer_create(void);
extern kern_return_t mk_timer_destroy(mach_port_name_t);
extern kern_return_t mk_timer_arm(mach_port_name_t, uint64_t expire_time);
extern kern_return_t mk_timer_cancel(mach_port_name_t, uint64_t* result_time);

static int failures;

static void check(int ok, const char* what)
{
	printf("%s: %s\n", ok ? "PASS" : "FAIL", what);
	if (!ok)
		failures++;
}

// monotonic wall time in ms, from a clock that does not go through mach_timebase_info
static double now_ms(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec * 1e3 + ts.tv_nsec / 1e6;
}

static int near_300ms(double ms)
{
	return ms >= 290 && ms <= 600;
}

static dispatch_semaphore_t done;
static double fired_ms;

static void fired(void* context)
{
	(void) context;
	fired_ms = now_ms();
	dispatch_semaphore_signal(done);
}

int main(void)
{
	mach_timebase_info_data_t tb;
	mach_timebase_info(&tb);
#if defined(__arm64__)
	check(tb.numer == 125 && tb.denom == 3, "arm64 timebase is 125/3");
	const double ticks_per_ms = 24000; // not from mach_timebase_info: what an arm64 Mac does
#else
	const double ticks_per_ms = 1e6 * tb.denom / tb.numer;
#endif
	const uint64_t ticks_per_300ms = (uint64_t) (300 * ticks_per_ms);

	// the tick rate: mach_absolute_time() over a 300 ms sleep, against a clock in plain ms
	uint64_t t0 = mach_absolute_time();
	double w0 = now_ms();
	struct timespec nap = { 0, 300000000 };
	nanosleep(&nap, NULL);
	uint64_t ticks = mach_absolute_time() - t0;
	double waited = now_ms() - w0;
	printf("%.1f ms took %llu ticks (%.0f per ms, expected %.0f)\n", waited, (unsigned long long) ticks, ticks / waited, ticks_per_ms);
	check(ticks / waited > ticks_per_ms * 0.95 && ticks / waited < ticks_per_ms * 1.05, "mach_absolute_time() counts 24000 ticks per ms");

	// an absolute dispatch deadline, built the way the Swift runtime builds it
	done = dispatch_semaphore_create(0);
	double start = now_ms();
#if defined(__arm64__)
	dispatch_time_t when = (clock_gettime_nsec_np(CLOCK_UPTIME_RAW) + 300000000ull) * 3 / 125;
#else
	dispatch_time_t when = clock_gettime_nsec_np(CLOCK_UPTIME_RAW) + 300000000ull;
#endif
	dispatch_after_f(when, dispatch_get_global_queue(QOS_CLASS_DEFAULT, 0), NULL, fired);
	check(dispatch_semaphore_wait(done, dispatch_time(DISPATCH_TIME_NOW, 3000000000ll)) == 0 && near_300ms(fired_ms - start),
		"a dispatch_after deadline 300 ms away fires after 300 ms");

	// mach_wait_until() takes ticks
	start = now_ms();
	mach_wait_until(mach_absolute_time() + ticks_per_300ms);
	check(near_300ms(now_ms() - start), "mach_wait_until(+300 ms of ticks) sleeps 300 ms");

	// mk_timer: arm in ticks, the port receives a message when it is due
	mach_port_name_t timer = mk_timer_create();
	struct { mach_msg_header_t header; mach_msg_trailer_t trailer; char pad[64]; } msg;
	start = now_ms();
	mk_timer_arm(timer, mach_absolute_time() + ticks_per_300ms);
	kern_return_t kr = mach_msg(&msg.header, MACH_RCV_MSG | MACH_RCV_TIMEOUT, 0, sizeof(msg), timer, 3000, MACH_PORT_NULL);
	check(kr == KERN_SUCCESS && near_300ms(now_ms() - start), "mk_timer armed 300 ms of ticks away fires after 300 ms");

	// mk_timer_cancel returns the expiry it cancelled, in ticks, and nothing arrives
	uint64_t expire = mach_absolute_time() + 10 * ticks_per_300ms, cancelled = 0;
	mk_timer_arm(timer, expire);
	mk_timer_cancel(timer, &cancelled);
	check(cancelled >= expire - ticks_per_300ms / 100 && cancelled <= expire + ticks_per_300ms / 100, "mk_timer_cancel reports the expiry in ticks");
	kr = mach_msg(&msg.header, MACH_RCV_MSG | MACH_RCV_TIMEOUT, 0, sizeof(msg), timer, 100, MACH_PORT_NULL);
	check(kr == MACH_RCV_TIMED_OUT, "a cancelled mk_timer does not fire");
	mk_timer_destroy(timer);

	// a timed semaphore wait takes seconds and nanoseconds, not ticks
	semaphore_t sem;
	semaphore_create(mach_task_self(), &sem, SYNC_POLICY_FIFO, 0);
	start = now_ms();
	kr = semaphore_timedwait(sem, (mach_timespec_t) { 0, 300000000 });
	check(kr == KERN_OPERATION_TIMED_OUT && near_300ms(now_ms() - start), "semaphore_timedwait(300 ms) times out after 300 ms");
	semaphore_destroy(mach_task_self(), sem);

	printf(failures ? "FAILED\n" : "PASS\n");
	return failures ? 1 : 0;
}
