/* SPDX-License-Identifier: GPL-3.0-only */
/* Copyright (C) 2026 Lubos Dolezel */

#include <errno.h>
#include <mach/mach.h>
#include <mach/mach_time.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>

/* Public XNU source, bsd/sys/work_interval.h. The SDK omits this header. */
typedef struct work_interval* work_interval_t;
int work_interval_create(work_interval_t* interval, uint32_t flags);
int work_interval_copy_port(work_interval_t interval, mach_port_t* port);
int work_interval_get_flags_from_port(mach_port_t port, uint32_t* flags);
int work_interval_join(work_interval_t interval);
int work_interval_join_port(mach_port_t port);
int work_interval_notify_simple(work_interval_t interval, uint64_t start, uint64_t deadline, uint64_t next_start);
int work_interval_leave(void);
int work_interval_destroy(work_interval_t interval);

enum {
    interval_joinable = 0x1,
    interval_group = 0x2,
    interval_unrestricted = 0x4,
};

static void* join_and_exit(void* argument)
{
    work_interval_t interval = argument;
    return (void*)(intptr_t)work_interval_join(interval);
}

int main(void)
{
    work_interval_t interval = NULL;
    int status = work_interval_create(&interval, interval_joinable);
    if (status != -1 || errno != EPERM) {
        fprintf(stderr, "Restricted create returned %d, errno %d\n", status, errno);
        return 1;
    }

    uint32_t requested = interval_joinable | interval_group | interval_unrestricted;
    if (work_interval_create(&interval, requested)) {
        perror("work_interval_create");
        return 1;
    }

    mach_port_t port = MACH_PORT_NULL;
    uint32_t flags = 0;
    if (work_interval_copy_port(interval, &port) ||
        work_interval_get_flags_from_port(port, &flags) || flags != requested) {
        fprintf(stderr, "Work-interval port flags were %#x (expected %#x)\n", flags, requested);
        return 1;
    }

    uint64_t start = mach_absolute_time();
    uint64_t deadline = start + 100000000;
    status = work_interval_notify_simple(interval, start, deadline, deadline);
    if (status != -1 || errno != EINVAL ||
        work_interval_join_port(port) ||
        work_interval_notify_simple(interval, start, deadline, deadline) ||
        work_interval_leave()) {
        perror("work-interval membership or notification");
        return 1;
    }

    pthread_t thread;
    void* result = NULL;
    if (pthread_create(&thread, NULL, join_and_exit, interval) ||
        pthread_join(thread, &result) || result) {
        fprintf(stderr, "Worker failed to join a work interval before exiting\n");
        return 1;
    }

    if (work_interval_destroy(interval) ||
        work_interval_get_flags_from_port(port, &flags) ||
        mach_port_deallocate(mach_task_self(), port) != KERN_SUCCESS ||
        work_interval_get_flags_from_port(port, &flags) != -1 || errno != EINVAL) {
        perror("work-interval port lifetime");
        return 1;
    }

    puts("PASS: work-interval membership, notification and port lifetime");
    return 0;
}
