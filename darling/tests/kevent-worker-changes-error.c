// Copyright (C) 2026 Lubos Dolezel
/*
 * A workqueue thread returns its changes in one list. A change that fails must not
 * keep the ones after it from being applied: the worker below returns one impossible
 * change followed by the rearm of its EV_DISPATCH pipe, ROUNDS times.
 */
#define PRIVATE 1
#include <dlfcn.h>
#include <stdatomic.h>
#include <stdio.h>
#include <sys/event.h>
#include <unistd.h>

// Use the public XNU definitions when the SDK omits these private declarations.
#ifndef KEVENT_FLAG_WORKQ
struct kevent_qos_s {
	uint64_t        ident;          /* identifier for this event */
	int16_t         filter;         /* filter for event */
	uint16_t        flags;          /* general flags */
	int32_t         qos;            /* quality of service */
	uint64_t        udata;          /* opaque user data identifier */
	uint32_t        fflags;         /* filter-specific flags */
	uint32_t        xflags;         /* extra filter-specific flags */
	int64_t         data;           /* filter-specific data */
	uint64_t        ext[4];         /* filter-specific extensions */
};
#define KEVENT_FLAG_WORKQ                        0x000020   /* interact with the default workq kq */
#endif

#define ROUNDS 20
#define UNREGISTERED 0x7ffffff0

typedef int (*workq_init)(void (*)(unsigned long), void (*)(void **, int *), int, int);
typedef int (*qos_syscall)(int, const struct kevent_qos_s *, int, struct kevent_qos_s *, int, void *, size_t *, unsigned int);

static int fds[2];
static int fail_first;
static _Atomic int reads;

static void ordinary_worker(unsigned long priority)
{
	(void)priority;
}

static void event_worker(void **payload, int *count)
{
	struct kevent_qos_s *events = *payload;
	int changes = 0;
	char byte;

	for (int i = 0; i < *count; i++) {
		// A failed change may be reported back, as xnu does.
		if (events[i].flags & EV_ERROR || events[i].ident != (uint64_t)fds[0])
			continue;
		if (read(fds[0], &byte, 1) == 1)
			atomic_fetch_add(&reads, 1);
		changes = 1;
	}
	if (changes) {
		changes = 0;
		if (fail_first)
			events[changes++] = (struct kevent_qos_s) {
				.ident = UNREGISTERED, .filter = EVFILT_USER, .flags = EV_ENABLE,
			};
		events[changes++] = (struct kevent_qos_s) {
			.ident = fds[0], .filter = EVFILT_READ, .flags = EV_ENABLE | EV_DISPATCH, .qos = 0x10ff,
		};
	}
	*count = changes;
}

static int run(const char *name, int fail)
{
	fail_first = fail;
	atomic_store(&reads, 0);
	for (int round = 1; round <= ROUNDS; round++) {
		if (write(fds[1], "x", 1) != 1)
			return 1;
		for (int i = 0; atomic_load(&reads) < round; i++) {
			if (i == 2000) {
				printf("FAIL %s: the pipe was delivered %d times, then no more\n", name, round - 1);
				return 1;
			}
			usleep(1000);
		}
		usleep(2000); // let the worker return its changes
	}
	printf("PASS %s: delivered %d times\n", name, ROUNDS);
	return 0;
}

int main(void)
{
	workq_init init = (workq_init)dlsym(RTLD_DEFAULT, "_pthread_workqueue_init_with_kevent");
	qos_syscall change = (qos_syscall)dlsym(RTLD_DEFAULT, "kevent_qos");
	struct kevent_qos_s failure;

	setvbuf(stdout, NULL, _IONBF, 0);
	if (!init || !change || pipe(fds) || init(ordinary_worker, event_worker, 0, 0))
		return 2;
	struct kevent_qos_s add = {
		.ident = fds[0], .filter = EVFILT_READ, .flags = EV_ADD | EV_DISPATCH, .qos = 0x10ff,
	};
	if (change(-1, &add, 1, &failure, 1, NULL, NULL, KEVENT_FLAG_WORKQ | KEVENT_FLAG_ERROR_EVENTS) != 0)
		return 2;
	return run("rearm alone", 0) || run("rearm after a change that fails", 1);
}
