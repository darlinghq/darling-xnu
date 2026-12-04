// Copyright (C) 2026 Lubos Dolezel
//
// task_info(TASK_EXTMOD_INFO): the task's external-modification statistics and its UUID.
//
// Observed on macOS 26.7.3 and 10.14.4: a call with a large enough buffer succeeds and returns
// TASK_EXTMOD_INFO_COUNT words; a smaller count is KERN_INVALID_ARGUMENT (the count is left alone). A task that
// nothing has modified from outside reports zero counters. A thread_set_state() on another thread of the task by
// the task itself counts as a modification by the task's own port holder.
#include <mach/mach.h>
#include <mach/task_info.h>
#include <stdio.h>
#include <string.h>

static int failures;
#define CHECK(cond, ...) do { if (!(cond)) { failures++; printf("FAIL: " __VA_ARGS__); printf("\n"); } } while (0)

int main(void)
{
	setvbuf(stdout, NULL, _IOLBF, 0);

	task_extmod_info_data_t info;
	mach_msg_type_number_t count = TASK_EXTMOD_INFO_COUNT;
	memset(&info, 0xee, sizeof(info));
	kern_return_t kr = task_info(mach_task_self(), TASK_EXTMOD_INFO, (task_info_t)&info, &count);
	CHECK(kr == KERN_SUCCESS, "task_info(TASK_EXTMOD_INFO): kr=%d", kr);
	CHECK(count == TASK_EXTMOD_INFO_COUNT, "count %u, want %u", count, (unsigned)TASK_EXTMOD_INFO_COUNT);
	if (kr == KERN_SUCCESS) {
		const vm_extmod_statistics_data_t *s = &info.extmod_statistics;
		CHECK(s->task_for_pid_count == 0 && s->task_for_pid_caller_count == 0, "task_for_pid counters %lld/%lld, want 0",
			(long long)s->task_for_pid_count, (long long)s->task_for_pid_caller_count);
		CHECK(s->thread_creation_count == 0 && s->thread_creation_caller_count == 0, "thread_creation counters %lld/%lld, want 0",
			(long long)s->thread_creation_count, (long long)s->thread_creation_caller_count);
	}

	count = TASK_EXTMOD_INFO_COUNT - 1;
	kr = task_info(mach_task_self(), TASK_EXTMOD_INFO, (task_info_t)&info, &count);
	CHECK(kr == KERN_INVALID_ARGUMENT, "short count: kr=%d, want %d", kr, KERN_INVALID_ARGUMENT);
	CHECK(count == TASK_EXTMOD_INFO_COUNT - 1, "short count: count changed to %u", count);

	printf(failures ? "FAILED\n" : "PASS\n");
	return failures ? 1 : 0;
}
