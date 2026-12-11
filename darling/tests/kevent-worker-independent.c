// Copyright (C) 2026 Lubos Dolezel
#define PRIVATE 1
#include <dlfcn.h>
#include <stdatomic.h>
#include <stdio.h>
#include <sys/event.h>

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
#include <unistd.h>

typedef int (*workq_init)(void (*)(unsigned long), void (*)(void **, int *), int, int);
typedef int (*qos_syscall)(int, const struct kevent_qos_s *, int, struct kevent_qos_s *, int, void *, size_t *, unsigned int);

static _Atomic unsigned first_started;
static _Atomic unsigned release_first;
static _Atomic unsigned first_returned;
static _Atomic unsigned second_started;
static _Atomic unsigned second_before_first_return;
static _Atomic unsigned unexpected;

static void ordinary_worker(unsigned long priority)
{
    (void)priority;
}

static void event_worker(void **payload, int *count)
{
    const struct kevent_qos_s *events = *payload;
    for (int i = 0; i < *count; i++) {
        switch (events[i].ident) {
        case 1:
            atomic_fetch_add(&first_started, 1);
            while (!atomic_load(&release_first))
                usleep(1000);
            atomic_fetch_add(&first_returned, 1);
            break;
        case 2:
            atomic_store(&second_before_first_return, !atomic_load(&first_returned));
            atomic_fetch_add(&second_started, 1);
            break;
        default:
            atomic_fetch_add(&unexpected, 1);
            break;
        }
    }
    *count = 0;
}

static int post(qos_syscall change, uint64_t ident, int qos)
{
    struct kevent_qos_s event = {
        .ident = ident, .filter = EVFILT_USER, .flags = EV_ADD | EV_ONESHOT,
        .qos = qos, .fflags = NOTE_TRIGGER,
    };
    struct kevent_qos_s failure;
    return change(-1, &event, 1, &failure, 1, NULL, NULL,
        KEVENT_FLAG_WORKQ | KEVENT_FLAG_ERROR_EVENTS | KEVENT_FLAG_IMMEDIATE);
}

static int await(_Atomic unsigned *counter)
{
    for (int i = 0; i < 2000; i++) {
        if (atomic_load(counter))
            return 1;
        usleep(1000);
    }
    return 0;
}

int main(void)
{
    workq_init init = (workq_init)dlsym(RTLD_DEFAULT, "_pthread_workqueue_init_with_kevent");
    qos_syscall change = (qos_syscall)dlsym(RTLD_DEFAULT, "kevent_qos");
    if (!init || !change || init(ordinary_worker, event_worker, 0, 0))
        return 2;

    if (post(change, 1, 0x4ff) != 0 || !await(&first_started)) {
        atomic_store(&release_first, 1);
        fprintf(stderr, "First QoS callback did not start\n");
        return 3;
    }
    int posted_second = post(change, 2, 0x10ff) == 0;
    int observed_overlap = posted_second && await(&second_started) &&
        atomic_load(&second_before_first_return);
    atomic_store(&release_first, 1);
    int both_delivered = await(&first_returned) && await(&second_started);

    printf("first=%u second=%u overlap=%d first_completed=%u unexpected=%u\n",
        atomic_load(&first_started), atomic_load(&second_started), observed_overlap,
        atomic_load(&first_returned), atomic_load(&unexpected));
    return !both_delivered || !observed_overlap || atomic_load(&unexpected) ||
        atomic_load(&first_started) != 1 || atomic_load(&second_started) != 1;
}
