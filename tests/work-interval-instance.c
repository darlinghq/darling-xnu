/* SPDX-License-Identifier: GPL-3.0-only */
/* Copyright (C) 2026 Lubos Dolezel */

#include <errno.h>
#include <mach/mach_time.h>
#include <stdint.h>
#include <stdio.h>

typedef struct work_interval* work_interval_t;
typedef struct work_interval_instance* work_interval_instance_t;

int work_interval_create(work_interval_t* interval, uint32_t flags);
int work_interval_join(work_interval_t interval);
int work_interval_leave(void);
int work_interval_destroy(work_interval_t interval);
work_interval_instance_t work_interval_instance_alloc(work_interval_t interval);
void work_interval_instance_clear(work_interval_instance_t instance);
void work_interval_instance_free(work_interval_instance_t instance);
void work_interval_instance_set_start(work_interval_instance_t instance, uint64_t start);
void work_interval_instance_set_deadline(work_interval_instance_t instance, uint64_t deadline);
void work_interval_instance_set_finish(work_interval_instance_t instance, uint64_t finish);
void work_interval_instance_set_complexity(work_interval_instance_t instance, uint64_t complexity);
int work_interval_instance_start(work_interval_instance_t instance);
int work_interval_instance_update(work_interval_instance_t instance);
int work_interval_instance_finish(work_interval_instance_t instance);

int main(void)
{
    const uint32_t joinable_group_unrestricted = 0x7;
    work_interval_t interval = NULL;
    if (work_interval_create(&interval, joinable_group_unrestricted)) {
        perror("work_interval_create");
        return 1;
    }

    work_interval_instance_t instance = work_interval_instance_alloc(interval);
    if (!instance) {
        perror("work_interval_instance_alloc");
        return 1;
    }

    uint64_t now = mach_absolute_time();
    work_interval_instance_clear(instance);
    work_interval_instance_set_start(instance, now);
    work_interval_instance_set_deadline(instance, now + 100000000);
    work_interval_instance_set_complexity(instance, UINT64_C(0x100000001));
    if (work_interval_instance_start(instance) != -1 || errno != EINVAL ||
        work_interval_instance_update(instance) || work_interval_instance_finish(instance)) {
        perror("instance operations before joining");
        return 1;
    }

    if (work_interval_join(interval) || work_interval_instance_start(instance)) {
        perror("instance start after joining");
        return 1;
    }
    work_interval_instance_set_deadline(instance, now + 200000000);
    work_interval_instance_set_complexity(instance, 2);
    work_interval_instance_set_finish(instance, mach_absolute_time());
    if (work_interval_instance_update(instance) || work_interval_instance_finish(instance) ||
        work_interval_leave() || work_interval_instance_start(instance) != -1 || errno != EINVAL) {
        perror("instance update, finish or leave");
        return 1;
    }

    work_interval_instance_free(instance);
    if (work_interval_destroy(interval)) {
        perror("work_interval_destroy");
        return 1;
    }

    puts("PASS: work-interval instance control");
    return 0;
}
