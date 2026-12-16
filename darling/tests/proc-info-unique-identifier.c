#define PRIVATE 1
#include <libproc.h>
#include <mach/mach.h>
#include <mach/task_info.h>
#include <stdint.h>
#include <stdio.h>
#include <sys/proc_info.h>
#include <unistd.h>

int main(void)
{
	struct {
		struct proc_uniqidentifierinfo info;
		uint64_t guard;
	} result = { .guard = UINT64_C(0x55aa55aa55aa55aa) };

	int size = proc_pidinfo(getpid(), PROC_PIDUNIQIDENTIFIERINFO, 0,
		&result, sizeof(result));
	if (size != sizeof(result.info) || result.guard != UINT64_C(0x55aa55aa55aa55aa)) {
		fprintf(stderr, "proc_pidinfo returned %d bytes with guard %#llx\n",
			size, (unsigned long long)result.guard);
		return 1;
	}

	audit_token_t token = {0};
	mach_msg_type_number_t count = TASK_AUDIT_TOKEN_COUNT;
	kern_return_t status = task_info(mach_task_self(), TASK_AUDIT_TOKEN,
		(task_info_t)&token, &count);
	if (status != KERN_SUCCESS || count != TASK_AUDIT_TOKEN_COUNT ||
		result.info.p_idversion == 0 || (uint32_t)result.info.p_idversion != token.val[7]) {
		fprintf(stderr, "task_info returned %d, process version %d, audit version %u\n",
			status, result.info.p_idversion, token.val[7]);
		return 1;
	}
	puts("ok");
	return 0;
}
