/* Copyright (C) 2026 Lubos Dolezel */

/*
 * Compile with the Darling SDK. Run each mode in a new guest process:
 * overcommit, workloop, workloop-overcommit, and mixed.
 */
#define PRIVATE 1
#include <dlfcn.h>
#include <errno.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/event.h>
#include <unistd.h>

enum { WaiterCount = 64 };
static const uint64_t pending_id = 0x90001d000;
static const uint64_t event_id = 0x90001c000;
static const uint64_t loop_id = 0x90001b000;
static atomic_int started;
static atomic_int finished;
static atomic_int error_count;
static atomic_bool released_by_worker;
static atomic_bool pending_delivered;
static atomic_bool releasing;
static int (*submit)(uint64_t, const struct kevent_qos_s *, int, struct kevent_qos_s *,
                     int, void *, size_t *, unsigned);

static int change(uint64_t ident, unsigned int command, unsigned short operation)
{
    struct kevent_qos_s note = {
        .ident = ident, .filter = EVFILT_WORKLOOP, .flags = operation,
        .fflags = command, .qos = 0x4ff,
    };
    struct kevent_qos_s result;
    int count = submit(loop_id, &note, 1, &result, 1, NULL, NULL,
                       KEVENT_FLAG_WORKLOOP | KEVENT_FLAG_IMMEDIATE | KEVENT_FLAG_ERROR_EVENTS);
    return count < 0 ? errno : count ? (int)result.data : 0;
}

static void wake_all(void)
{
    for (unsigned i = 1; i <= WaiterCount; ++i) {
        int error = change(i, NOTE_WL_SYNC_WAKE, EV_ADD | EV_DISABLE);
        if (error && error != EALREADY)
            atomic_fetch_add(&error_count, 1);
    }
}

static void worker(unsigned long priority)
{
    (void)priority;
    int index = atomic_fetch_add(&started, 1) + 1;
    if (index <= WaiterCount) {
        if (change(index, NOTE_WL_SYNC_WAIT, EV_ADD | EV_DISABLE))
            atomic_fetch_add(&error_count, 1);
    } else {
        wake_all();
        atomic_store(&released_by_worker, 1);
    }
    atomic_fetch_add(&finished, 1);
}

static void kevent_worker(void **events, int *count)
{
    (void)events;
    *count = 0;
}

static void workloop_worker(uint64_t *id, void **events, int *count)
{
    struct kevent_qos_s *event = *events;
    if (*count != 1 || event->ident != *id || event->filter != EVFILT_WORKLOOP)
        atomic_fetch_add(&error_count, 1);
    if (*id == pending_id) {
        if (!atomic_load(&releasing))
            atomic_fetch_add(&error_count, 1);
        atomic_store(&pending_delivered, true);
        *count = 0;
        return;
    }
    if (*id != event_id)
        atomic_fetch_add(&error_count, 1);
    atomic_store(&releasing, true);
    wake_all();
    atomic_store(&released_by_worker, 1);
    atomic_fetch_add(&finished, 1);
    *count = 0;
}

static int request_workloop_event(uint64_t id, bool overcommit)
{
    struct kevent_qos_s note = {
        .ident = id, .filter = EVFILT_WORKLOOP,
        .flags = EV_ADD | EV_ENABLE, .fflags = NOTE_WL_THREAD_REQUEST,
        .qos = (int32_t)(overcommit ? 0x800004ffu : 0x4ffu),
    };
    struct kevent_qos_s result;
    int count = submit(id, &note, 1, &result, 1, NULL, NULL,
                       KEVENT_FLAG_WORKLOOP | KEVENT_FLAG_IMMEDIATE | KEVENT_FLAG_ERROR_EVENTS);
    return count < 0 ? errno : count ? (int)result.data : 0;
}

int main(int argc, char **argv)
{
    if (argc != 2 || (strcmp(argv[1], "overcommit") && strcmp(argv[1], "workloop") &&
                       strcmp(argv[1], "workloop-overcommit") && strcmp(argv[1], "mixed")))
        return 2;
    bool workloop_request = strcmp(argv[1], "overcommit") != 0;
    bool expect_immediate = strcmp(argv[1], "workloop") != 0;
    bool mixed = !strcmp(argv[1], "mixed");
    int (*init)(void (*)(unsigned long), void (*)(void **, int *),
                void (*)(uint64_t *, void **, int *), int, int) =
        dlsym(RTLD_DEFAULT, "_pthread_workqueue_init_with_workloop");
    int (*add)(int, unsigned long) = dlsym(RTLD_DEFAULT, "_pthread_workqueue_addthreads");
    submit = dlsym(RTLD_DEFAULT, "kevent_id");
    if (!init || !add || !submit)
        return 2;
    int status = init(worker, kevent_worker, workloop_worker, 0, 0);
    printf("init=%d\n", status);
    fflush(stdout);
    if (status)
        return 3;
    status = add(WaiterCount, 0x4ff);
    printf("request=%d\n", status);
    fflush(stdout);
    if (status)
        return 4;
    for (int i = 0; i < 250 && atomic_load(&started) < WaiterCount; ++i)
        usleep(20000);
    printf("saturated=%d live waiters=%d\n", atomic_load(&started), atomic_load(&finished));
    if (atomic_load(&started) != WaiterCount || atomic_load(&finished) != 0)
        return 5;
    const unsigned long overcommit = 0x80000000u;
    if (mixed) {
        if (request_workloop_event(pending_id, false))
            return 6;
        for (int i = 0; i < 15 && !atomic_load(&pending_delivered); ++i)
            usleep(20000);
        if (atomic_load(&pending_delivered))
            fprintf(stderr, "constrained workloop dispatched at the limit\n");
    }
    status = workloop_request ? request_workloop_event(event_id, expect_immediate) : add(1, overcommit | 0x4ff);
    printf("release request=%d\n", status);
    fflush(stdout);
    if (status)
        return 6;
    for (int i = 0; i < 250 && atomic_load(&finished) <= WaiterCount; ++i)
        usleep(20000);
    bool progressed = atomic_load(&released_by_worker);
    printf("before fallback started=%d finished=%d independent wake=%d errors=%d\n",
           atomic_load(&started), atomic_load(&finished), progressed, atomic_load(&error_count));
    fflush(stdout);
    if (!progressed)
        wake_all();
    for (int i = 0; i < 250 && atomic_load(&finished) <= WaiterCount; ++i)
        usleep(20000);
    if (mixed)
        for (int i = 0; i < 250 && !atomic_load(&pending_delivered); ++i)
            usleep(20000);
    printf("final started=%d finished=%d errors=%d pending delivered=%d\n",
           atomic_load(&started), atomic_load(&finished), atomic_load(&error_count),
           atomic_load(&pending_delivered));
    return progressed == expect_immediate && atomic_load(&finished) == WaiterCount + 1 &&
           !atomic_load(&error_count) && (!mixed || atomic_load(&pending_delivered)) ? 0 : 1;
}
