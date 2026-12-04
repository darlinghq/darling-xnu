#include <darling/emulation/xnu_syscall/bsd/impl/misc/os_fault_with_payload.h>

#include <sys/errno.h>

// Mirrors XNU abort_with_payload_internal() (kern_exit.c) for faults: EQFULL after 5 per process, else 0.
// The diagnostic report XNU files is not generated; payload and reason string are never read.
// Every call counts toward the five, as on macOS 26.7.3 and 10.14.4, where a call that is made while the report
// of the previous one on the same thread is still being handled fails with EBUSY (and also counts). That timing
// dependent answer is not emulated: no report is ever pending here.
// Test: tests/src/os-fault-with-payload.c
#define USER_FAULTS_PER_PROC 5

static unsigned int user_faults;

long sys_os_fault_with_payload(unsigned int reason_namespace, unsigned long long reason_code, void *payload, unsigned int payload_size, const char *reason_string, unsigned long long reason_flags)
{
	(void) reason_namespace;
	(void) reason_code;
	(void) payload;
	(void) payload_size;
	(void) reason_string;
	(void) reason_flags;

	unsigned int old_value = __atomic_load_n(&user_faults, __ATOMIC_RELAXED);
	for (;;)
	{
		if (old_value >= USER_FAULTS_PER_PROC)
			return -EQFULL;
		if (__atomic_compare_exchange_n(&user_faults, &old_value, old_value + 1, 0, __ATOMIC_RELAXED, __ATOMIC_RELAXED))
			return 0;
	}
}

void os_fault_with_payload_postfork_child(void)
{
	// the child is a new process in XNU and starts with an empty quota
	__atomic_store_n(&user_faults, 0, __ATOMIC_RELAXED);
}
