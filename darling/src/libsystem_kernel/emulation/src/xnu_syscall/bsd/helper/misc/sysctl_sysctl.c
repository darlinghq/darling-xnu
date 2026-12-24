#include <darling/emulation/xnu_syscall/bsd/helper/misc/sysctl_sysctl.h>

#include <mach/machine.h>
#include <sys/errno.h>

#include <darlingserver/rpc.h>

#include <darling/emulation/xnu_syscall/bsd/helper/misc/binpref.h>

enum {
	_PROC_CPUTYPE = 1000,
	_PROC_TRANSLATED,
	_PROC_EXEC_AFFINITY,
};

static sysctl_handler(handle_proc_cputype);
#if defined(__arm64__) || defined(__aarch64__)
static sysctl_handler(handle_proc_translated);
#endif
static sysctl_handler(handle_proc_exec_affinity);

const struct known_sysctl sysctls_sysctl[] = {
	{ .oid = _PROC_CPUTYPE, .type = CTLTYPE_INT, .exttype = "I", .name = "proc_cputype", .handler = handle_proc_cputype },
// Only Apple silicon has it: macOS on Intel (26.7.3 and 10.14.4) answers ENOENT, arm64 answers 0, and 1 under Rosetta
#if defined(__arm64__) || defined(__aarch64__)
	{ .oid = _PROC_TRANSLATED, .type = CTLTYPE_INT, .exttype = "I", .name = "proc_translated", .handler = handle_proc_translated },
#endif
	{ .oid = _PROC_EXEC_AFFINITY, .type = CTLTYPE_INT, .exttype = "I", .name = "proc_exec_affinity", .handler = handle_proc_exec_affinity },
	{ .oid = -1 }
};

sysctl_handler(handle_proc_cputype)
{
	if (nlen < 3)
		return -ENOENT;

	bool is64bit;
	if (dserver_rpc_task_is_64_bit(name[2], &is64bit) < 0) {
		return -ENOENT;
	}

	if (*oldlen < sizeof(int))
		return -EINVAL;

#if defined(__i386__) || defined(__x86_64__)
	*((unsigned int*) old) = CPU_TYPE_I386;
#elif defined(__arm__) || defined(__aarch64__)
	*((unsigned int*) old) = CPU_TYPE_ARM;
#else
#	warning Missing code for this arch!
	*((unsigned int*) old) = 0;
#endif

	if (is64bit)
		*((unsigned int*) old) |= CPU_ARCH_ABI64;


	return 0;
}

#if defined(__arm64__) || defined(__aarch64__)
sysctl_handler(handle_proc_translated)
{
	// Code runs natively on the host CPU, never under binary translation
	sysctl_handle_size(sizeof(int));
	*((int*) old) = 0;
	return 0;
}
#endif

// The architecture of a universal binary that the programs this process starts prefer (see binpref.c). The old value
// is returned, a new one (a cpu type, or 0 for none) is set; the call is the documented way to run the PowerPC half of
// a universal program under Rosetta (Universal Binary Programming Guidelines, appendix on Rosetta).
sysctl_handler(handle_proc_exec_affinity)
{
	cpu_type_t old_value;

	if (_new != NULL && newlen != sizeof(cpu_type_t))
		return -EINVAL;
	if (old != NULL)
	{
		if (*oldlen < sizeof(cpu_type_t))
			return -ENOMEM;
		*oldlen = sizeof(cpu_type_t);
	}

	if (_new != NULL)
		old_value = exec_affinity_set(*(cpu_type_t*) _new);
	else
		old_value = exec_affinity_get();

	if (old != NULL)
		*(cpu_type_t*) old = old_value;
	return 0;
}
