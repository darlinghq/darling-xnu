// Copyright (C) 2026 Lubos Dolezel
// pthread_cancel() of a thread blocked in mach_msg(): a receive made with MACH_RCV_INTERRUPT (and a send with
// MACH_SEND_INTERRUPT that waits for room in a full queue) returns MACH_RCV_INTERRUPTED (MACH_SEND_INTERRUPTED),
// so that the thread gets to act on the cancel. The interruption happens once, and only to a call that is blocked
// when the thread is marked: the marked thread's later calls, and a call that starts after the mark, wait as
// usual. A call without the *_INTERRUPT option stays blocked. mach_msg() is not a cancellation point.
// Observed on macOS 26.7.3 (x86_64).
#include <mach/mach.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

static mach_port_t port;
static atomic_int go;
static int failures;

struct rcv_msg {
	mach_msg_header_t h;
	char body[256];
};

static mach_msg_return_t rcv(mach_msg_option_t extra, mach_msg_timeout_t ms)
{
	struct rcv_msg msg;
	return mach_msg(&msg.h, MACH_RCV_MSG | extra, 0, sizeof(msg), port, ms, MACH_PORT_NULL);
}

static mach_msg_return_t snd(mach_msg_option_t extra, mach_msg_timeout_t ms)
{
	mach_msg_header_t h = { 0 };
	h.msgh_bits = MACH_MSGH_BITS(MACH_MSG_TYPE_MAKE_SEND, 0);
	h.msgh_size = sizeof(h);
	h.msgh_remote_port = port;
	h.msgh_id = 1;
	return mach_msg(&h, MACH_SEND_MSG | extra, sizeof(h), 0, MACH_PORT_NULL, ms, MACH_PORT_NULL);
}

static void expect(const char* what, mach_msg_return_t got, mach_msg_return_t want)
{
	if (got != want) {
		printf("FAIL: %s: 0x%x, expected 0x%x\n", what, got, want);
		failures++;
	}
}

// blocked in a receive when cancelled
static void* blocked_receiver(void* arg)
{
	(void) arg;
	expect("a blocked MACH_RCV_INTERRUPT receive", rcv(MACH_RCV_INTERRUPT, 0), MACH_RCV_INTERRUPTED);
	expect("the marked thread's next receive", rcv(MACH_RCV_INTERRUPT | MACH_RCV_TIMEOUT, 200), MACH_RCV_TIMED_OUT);
	pthread_testcancel();
	printf("FAIL: the thread was not cancelled at pthread_testcancel()\n");
	failures++;
	return NULL;
}

// marked while running, then receives
static void* running_receiver(void* arg)
{
	(void) arg;
	while (!atomic_load(&go))
		;
	expect("a receive after the mark", rcv(MACH_RCV_INTERRUPT | MACH_RCV_TIMEOUT, 200), MACH_RCV_TIMED_OUT);
	pthread_testcancel();
	return NULL;
}

// blocked in a receive without MACH_RCV_INTERRUPT when cancelled
static void* plain_receiver(void* arg)
{
	(void) arg;
	expect("a blocked receive without MACH_RCV_INTERRUPT", rcv(MACH_RCV_TIMEOUT, 600), MACH_RCV_TIMED_OUT);
	pthread_testcancel();
	return NULL;
}

// blocked in a send to a full queue when cancelled
static void* blocked_sender(void* arg)
{
	(void) arg;
	expect("a blocked MACH_SEND_INTERRUPT send", snd(MACH_SEND_INTERRUPT, 0), MACH_SEND_INTERRUPTED);
	pthread_testcancel();
	return NULL;
}

static void run(void* (*fn)(void*), const char* name, int wait_ms, int set_go)
{
	pthread_t t;
	void* ret = NULL;
	atomic_store(&go, 0);
	pthread_create(&t, NULL, fn, NULL);
	usleep(wait_ms * 1000);
	pthread_cancel(t);
	if (set_go)
		atomic_store(&go, 1);
	pthread_join(t, &ret);
	if (ret != PTHREAD_CANCELED) {
		printf("FAIL: %s: the thread was not cancelled\n", name);
		failures++;
	}
}

static void* watchdog(void* arg)
{
	(void) arg;
	sleep(20);
	printf("FAIL: a cancelled thread stayed blocked\n");
	_exit(1);
}

int main(void)
{
	setvbuf(stdout, NULL, _IONBF, 0);
	pthread_t w;
	pthread_create(&w, NULL, watchdog, NULL);

	if (mach_port_allocate(mach_task_self(), MACH_PORT_RIGHT_RECEIVE, &port) != KERN_SUCCESS)
		return 2;

	run(blocked_receiver, "blocked receive", 200, 0);
	run(running_receiver, "receive after the mark", 100, 1);
	run(plain_receiver, "receive without MACH_RCV_INTERRUPT", 200, 0);

	// fill the queue: a send then waits for room
	mach_port_limits_t limits = { .mpl_qlimit = 1 };
	mach_port_set_attributes(mach_task_self(), port, MACH_PORT_LIMITS_INFO, (mach_port_info_t) &limits, MACH_PORT_LIMITS_INFO_COUNT);
	if (snd(MACH_SEND_TIMEOUT, 0) != MACH_MSG_SUCCESS || snd(MACH_SEND_TIMEOUT, 0) != MACH_SEND_TIMED_OUT) {
		printf("FAIL: could not fill the queue\n");
		return 1;
	}
	run(blocked_sender, "blocked send", 200, 0);

	if (failures == 0)
		printf("PASS: pthread_cancel() interrupts a blocked mach_msg() with *_INTERRUPT once\n");
	return failures != 0;
}
