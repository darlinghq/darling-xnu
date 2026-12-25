#include <darling/emulation/xnu_syscall/bsd/helper/misc/sysctl_kern.h>
#include <darling/emulation/xnu_syscall/bsd/helper/misc/sysctl_vm.h>

#include <sys/errno.h>
#include <sys/syslimits.h>

#include <darling/emulation/xnu_syscall/bsd/helper/misc/sysctl_proc.h>
#include <darling/emulation/xnu_syscall/bsd/impl/misc/getrlimit.h>
#include <darling/emulation/xnu_syscall/bsd/impl/bsdthread/workq_kernreturn.h>
#include <darling/emulation/linux_premigration/ext/sysinfo.h>
#include <darling/emulation/linux_premigration/ext/syslog.h>
#include <darling/emulation/linux_premigration/ext/sys/linux_time.h>
#include <darling/emulation/linux_premigration/ext/sys/utsname.h>
#include <darling/emulation/linux_premigration/linux-syscalls/linux.h>
#include <darling/emulation/common/base.h>
#include <darling/emulation/xnu_syscall/bsd/impl/time/gettimeofday.h>
#include <darling/emulation/conversion/errno.h>
#include <darling/emulation/conversion/fcntl/open.h>
#include <darling/emulation/common/simple.h>
#include <darling/emulation/xnu_syscall/bsd/impl/fcntl/open.h>
#include <darling/emulation/xnu_syscall/bsd/impl/unistd/read.h>
#include <darling/emulation/xnu_syscall/bsd/impl/unistd/close.h>
#include <darling/emulation/linux_premigration/elfcalls_wrapper.h>

#include <darling/emulation/xnu_syscall/bsd/helper/misc/readline.h>
#include <darling/emulation/common/string.h>
#include <darling/emulation/xnu_syscall/bsd/helper/misc/host_platform.h>
#include <darling/emulation/xnu_syscall/bsd/helper/misc/platform_identity.h>
#include "proc_boottime.h"

#include <darling-config.h>

#define _KERN_BOOTSESSIONUUID 1100
// the number macOS 26.7.3 gives kern.iossupportversion
#define _KERN_IOSSUPPORTVERSION 142
// the number of threads of a task that macOS 10.14.4 reports
#define NUM_TASKTHREADS 2048

enum {
	_KERN_MSGBUF = 1000,
	_KERN_OSPRODUCTVERSION,
	_KERN_SECURE_KERNEL,
	_KERN_MEMORYSTATUS_LEVEL,
	_KERN_NUM_FILES,
	_KERN_HV_VMM_PRESENT,
	_KERN_OSVARIANT_STATUS,
	_KERN_OSRELEASETYPE,
	_KERN_BOOTARGS,
	_KERN_MAX_TASK_PMEM,
	_KERN_NUM_TASKTHREADS,
	_KERN_WQ_MAX_THREADS,
	_KERN_WQ_MAX_CONSTRAINED_THREADS,

	_KERN_SEMMNS = 1000,
};

static sysctl_handler(handle_msgbuf);
static sysctl_handler(handle_proc);
static sysctl_handler(handle_procargs32);
static sysctl_handler(handle_argmax);
static sysctl_handler(handle_boottime);
static sysctl_handler(handle_ostype);
static sysctl_handler(handle_hostname);
static sysctl_handler(handle_domainname);
static sysctl_handler(handle_osrelease);
static sysctl_handler(handle_iossupportversion);
static sysctl_handler(handle_version);
static sysctl_handler(handle_osversion);
static sysctl_handler(handle_maxproc);
static sysctl_handler(handle_maxprocperuid);
static sysctl_handler(handle_num_taskthreads);
static sysctl_handler(handle_wq_max_threads);
static sysctl_handler(handle_wq_max_constrained_threads);
static sysctl_handler(handle_memorystatus_level);
static sysctl_handler(handle_max_task_pmem);
static sysctl_handler(handle_maxfiles);
static sysctl_handler(handle_maxfilesperproc);
static sysctl_handler(handle_num_files);
static sysctl_handler(handle_netboot);
static sysctl_handler(handle_safeboot);
static sysctl_handler(handle_usrstack32);
static sysctl_handler(handle_usrstack64);
static sysctl_handler(handle_sysv_semmns);
static sysctl_handler(handle_osproductversion);
static sysctl_handler(handle_osrevision);
static sysctl_handler(handle_hv_vmm_present);
static sysctl_handler(handle_osvariant_status);
static sysctl_handler(handle_osreleasetype);
static sysctl_handler(handle_bootargs);
static sysctl_handler(handle_bootsessionuuid);
static sysctl_handler(handle_secure_kernel);

extern int _sysctl_proc(int what, int flag, struct kinfo_proc* out, unsigned long* buflen);
extern int _sysctl_procargs(int pid, char* buf, unsigned long* buflen);
extern int strlcpy(char* dst, const char* src, __SIZE_TYPE__ dst_size);
extern __SIZE_TYPE__ strlen(const char* str);

const struct known_sysctl sysctls_kern_sysv[] = {
	{ .oid = _KERN_SEMMNS, .type = CTLTYPE_INT, .exttype = "I", .name = "semmns", .handler = handle_sysv_semmns },
	{ .oid = -1 }
};

const struct known_sysctl sysctls_kern[] = {
	{ .oid = _KERN_MEMORYSTATUS_LEVEL, .type = CTLTYPE_INT, .exttype = "I", .name = "memorystatus_level", .handler = handle_memorystatus_level },
	{ .oid = _KERN_MAX_TASK_PMEM, .type = CTLTYPE_INT, .exttype = "I", .name = "max_task_pmem", .handler = handle_max_task_pmem },
	{ .oid = _KERN_MSGBUF, .type = CTLTYPE_STRING, .exttype = "S", .name = "msgbuf", .handler = handle_msgbuf },
	{ .oid = KERN_PROC, .type = CTLTYPE_STRUCT, .exttype = "", .name = "proc", .handler = handle_proc },
	{ .oid = KERN_PROCARGS2, .type = CTLTYPE_STRUCT, .exttype = "", .name = "procargs2", .handler = handle_procargs32 },
	{ .oid = KERN_ARGMAX, .type = CTLTYPE_INT, .exttype = "I", .name = "argmax", .handler = handle_argmax },
	{ .oid = KERN_MAXPROC, .type = CTLTYPE_INT, .exttype = "I", .name = "maxproc", .handler = handle_maxproc },
	{ .oid = KERN_MAXPROCPERUID, .type = CTLTYPE_INT, .exttype = "I", .name = "maxprocperuid", .handler = handle_maxprocperuid },
	{ .oid = KERN_MAXFILES, .type = CTLTYPE_INT, .exttype = "I", .name = "maxfiles", .handler = handle_maxfiles },
	{ .oid = KERN_MAXFILESPERPROC, .type = CTLTYPE_INT, .exttype = "I", .name = "maxfilesperproc", .handler = handle_maxfilesperproc },
	{ .oid = _KERN_NUM_TASKTHREADS, .type = CTLTYPE_INT, .exttype = "I", .name = "num_taskthreads", .handler = handle_num_taskthreads },
	{ .oid = _KERN_WQ_MAX_THREADS, .type = CTLTYPE_INT, .exttype = "I", .name = "wq_max_threads", .handler = handle_wq_max_threads },
	{ .oid = _KERN_WQ_MAX_CONSTRAINED_THREADS, .type = CTLTYPE_INT, .exttype = "I", .name = "wq_max_constrained_threads", .handler = handle_wq_max_constrained_threads },
	{ .oid = _KERN_NUM_FILES, .type = CTLTYPE_INT, .exttype = "I", .name = "num_files", .handler = handle_num_files },
	{ .oid = KERN_NETBOOT, .type = CTLTYPE_INT, .exttype = "I", .name = "netboot", .handler = handle_netboot },
	{ .oid = KERN_SAFEBOOT, .type = CTLTYPE_INT, .exttype = "I", .name = "safeboot", .handler = handle_safeboot },
	{ .oid = KERN_BOOTTIME, .type = CTLTYPE_STRUCT, .exttype = "S,timeval", .name = "boottime", .handler = handle_boottime },
	{ .oid = KERN_OSTYPE, .type = CTLTYPE_STRING, .exttype = "S", .name = "ostype", .handler = handle_ostype },
	{ .oid = KERN_HOSTNAME, .type = CTLTYPE_STRING, .exttype = "S", .name = "hostname", .handler = handle_hostname },
	{ .oid = KERN_DOMAINNAME, .type = CTLTYPE_STRING, .exttype = "S", .name = "domainname", .handler = handle_domainname },
	{ .oid = KERN_OSRELEASE, .type = CTLTYPE_STRING, .exttype = "S", .name = "osrelease", .handler = handle_osrelease },
	{ .oid = KERN_VERSION, .type = CTLTYPE_STRING, .exttype = "S", .name = "version", .handler = handle_version },
	{ .oid = KERN_OSVERSION, .type = CTLTYPE_STRING, .exttype = "S", .name = "osversion", .handler = handle_osversion },
	{ .oid = KERN_USRSTACK32, .type = CTLTYPE_INT, .exttype = "I", .name = "usrstack", .handler = handle_usrstack32 },
	{ .oid = KERN_USRSTACK64, .type = CTLTYPE_QUAD, .exttype = "Q", .name = "usrstack64", .handler = handle_usrstack64 },
	{ .oid = _KERN_OSPRODUCTVERSION, .type = CTLTYPE_STRING, .exttype = "S", .name = "osproductversion", .handler = handle_osproductversion },
	{ .oid = _KERN_IOSSUPPORTVERSION, .type = CTLTYPE_STRING, .exttype = "S", .name = "iossupportversion", .handler = handle_iossupportversion },
	{ .oid = KERN_OSREV, .type = CTLTYPE_INT, .exttype = "I", .name = "osrevision", .handler = handle_osrevision },
	{ .oid = _KERN_HV_VMM_PRESENT, .type = CTLTYPE_INT, .exttype = "I", .name = "hv_vmm_present", .handler = handle_hv_vmm_present },
	{ .oid = _KERN_OSVARIANT_STATUS, .type = CTLTYPE_QUAD, .exttype = "Q", .name = "osvariant_status", .handler = handle_osvariant_status },
	{ .oid = _KERN_OSRELEASETYPE, .type = CTLTYPE_STRING, .exttype = "S", .name = "osreleasetype", .handler = handle_osreleasetype },
	{ .oid = _KERN_BOOTARGS, .type = CTLTYPE_STRING, .exttype = "S", .name = "bootargs", .handler = handle_bootargs },
	{ .oid = _KERN_BOOTSESSIONUUID, .type = CTLTYPE_STRING, .exttype = "S", .name = "bootsessionuuid", .handler = handle_bootsessionuuid },
	{ .oid = _KERN_SECURE_KERNEL, .type = CTLTYPE_INT, .exttype = "I", .name = "secure_kernel", .handler = handle_secure_kernel },
	{ .oid = KERN_SYSV, .type = CTLTYPE_NODE, .exttype = "", .name = "sysv", .subctls = sysctls_kern_sysv },
	{ .oid = -1 }
};

sysctl_handler(handle_msgbuf)
{
	if (*oldlen <= 8)
	{
		// Caller is asking for buffer size
		if (*oldlen < sizeof(int))
			return -EINVAL;

		*((int*) old) = __linux_syslog(SYSLOG_ACTION_SIZE_BUFFER, NULL, 0);
	}
	else
	{
		// Caller is asking for buffer contents
		int ret;

		ret = __linux_syslog(SYSLOG_ACTION_READ_ALL, (char*) old, *oldlen);
		if (ret < 0)
			return errno_linux_to_bsd(ret);

		*oldlen = ret;
	}
	return 0;
}

sysctl_handler(handle_proc)
{
	// KERN_PROC_ALL takes no argument, so its name has three components.
	if (nlen == 3 && name[2] == KERN_PROC_ALL)
		return _sysctl_proc(KERN_PROC_ALL, 0, (struct kinfo_proc*) old, oldlen);
	if (nlen < 4)
		return -ENOENT;
	return _sysctl_proc(name[2], name[3], (struct kinfo_proc*) old, oldlen);
}

sysctl_handler(handle_procargs32)
{
	if (nlen < 3)
		return -ENOENT;
	return _sysctl_procargs(name[2], (char*) old, oldlen);
}

sysctl_handler(handle_argmax)
{
	struct xnu_rlimit lim;
	unsigned long long argmax;
	int r;
	int* ovalue = (int*) old;

	r = sys_getrlimit(BSD_RLIMIT_STACK, &lim);
	if (r < 0)
		return r;

	// macOS reports the fixed ARG_MAX whatever the stack limit is. Linux
	// lets exec() take a quarter of the stack limit, so report that when it
	// is lower; an unlimited stack must not overflow the int.
	argmax = lim.rlim_cur / 4;
	if (argmax > ARG_MAX)
		argmax = ARG_MAX;

	if (ovalue != NULL)
		*ovalue = (int) argmax;
	*oldlen = sizeof(int);
	return 0;
}

// Linux clock IDs (Darwin's <time.h> numbers its clocks differently).
#define LINUX_CLOCK_REALTIME 0
#define LINUX_CLOCK_BOOTTIME 7

// Last boot time read from /proc/stat, in seconds; 0 until the first read.
static unsigned long boottime_cache;

static int read_proc_boottime(unsigned long* seconds)
{
	int fd = sys_open_nocancel("/proc/stat", BSD_O_RDONLY, 0);
	if (fd < 0)
		return fd;
	struct rdline_buffer buffer;
	_readline_init(&buffer);
	const char* line;
	*seconds = 0;
	while ((line = _readline(fd, &buffer)) != NULL)
	{
		if (strncmp(line, "btime ", 6) == 0)
		{
			if (!parse_proc_boottime(line + 6, seconds))
				*seconds = 0;
			break;
		}
	}
	close_internal(fd);
	return *seconds ? 0 : -EIO;
}

// Reads a Linux clock from the vDSO, or with the system call where there is none.
static bool read_linux_clock(int clock, struct timespec* time)
{
	return __darling_vdso_clock_gettime(clock, time) == 0
		|| LINUX_SYSCALL(__NR_clock_gettime, clock, time) >= 0;
}

// Linux derives btime from the offset between CLOCK_REALTIME and
// CLOCK_BOOTTIME, which only moves when the wall clock is set. Libc reads
// kern.boottime twice for every CLOCK_MONOTONIC query, so keep the last
// btime and only go back to /proc/stat when the current offset has left
// the second that btime describes.
static bool boottime_cache_valid(unsigned long seconds)
{
	struct timespec boot, real;

	if (seconds == 0)
		return false;
	if (!read_linux_clock(LINUX_CLOCK_BOOTTIME, &boot) || !read_linux_clock(LINUX_CLOCK_REALTIME, &real))
		return false;

	long long offset_ns = (long long)(real.tv_sec - boot.tv_sec) * 1000000000LL
		+ (real.tv_nsec - boot.tv_nsec);
	long long cached_ns = (long long)seconds * 1000000000LL;

	return offset_ns >= cached_ns && offset_ns < cached_ns + 1000000000LL;
}

sysctl_handler(handle_boottime)
{
	if (_new != NULL || newlen != 0)
		return -EPERM;
	if (old == NULL)
	{
		*oldlen = sizeof(struct bsd_timeval);
		return 0;
	}
	if (*oldlen < sizeof(struct bsd_timeval))
		return -EINVAL;

	unsigned long seconds = __atomic_load_n(&boottime_cache, __ATOMIC_RELAXED);
	if (!boottime_cache_valid(seconds))
	{
		int err = read_proc_boottime(&seconds);
		if (err < 0)
			return err;
		__atomic_store_n(&boottime_cache, seconds, __ATOMIC_RELAXED);
	}

	struct bsd_timeval* value = old;
	value->tv_sec = seconds;
	value->tv_usec = 0;
	*oldlen = sizeof(*value);
	return 0;
}

sysctl_handler(handle_ostype)
{
	const char* s = EMULATED_SYSNAME;

	return copyout_string(s, (char*) old, oldlen);
}

sysctl_handler(handle_osrelease)
{
	const char* s = EMULATED_RELEASE;
	const dserver_platform_identity_t* identity = platform_identity();
	if (identity != NULL && identity->os_release[0] != '\0')
		s = identity->os_release;

	return copyout_string(s, (char*) old, oldlen);
}

sysctl_handler(handle_version)
{
	const char* rel = EMULATED_RELEASE;
	const dserver_platform_identity_t* identity = platform_identity();
	if (identity != NULL && identity->os_release[0] != '\0')
		rel = identity->os_release;

	// A 128-byte buffer is plenty for "Darwin Kernel Version " (22 bytes) plus
	// the release string, which is capped at DSERVER_PLATFORM_IDENTITY_STRING_MAX (64 bytes).
	char buf[128];
	__simple_sprintf(buf, "Darwin Kernel Version %s", rel);
	return copyout_string(buf, (char*) old, oldlen);
}

sysctl_handler(handle_osversion)
{
	const char* s = EMULATED_OSVERSION;
	const dserver_platform_identity_t* identity = platform_identity();
	if (identity != NULL && identity->os_version[0] != '\0')
		s = identity->os_version;

	return copyout_string(s, (char*) old, oldlen);
}


static struct linux_utsname lu;
struct linux_utsname* need_uname(void)
{
#ifndef VARIANT_DYLD
	// Cache __linux_uname results
	if (!lu.sysname[0])
	{
		__linux_uname(&lu);
	}
#endif
	return &lu;
}

sysctl_handler(handle_hostname)
{
	int rv = 0;
	
	need_uname();
	copyout_string_truncated(lu.nodename, (char*) old, oldlen);
	
	if (_new && newlen > 0)
	{
		// QUIRK: on Android the host name is not settable and the call
		// fails with EPERM, as for an unprivileged caller on macOS (setting
		// the host name needs privilege there). The call is not forwarded:
		// on the Android kernels observed, issuing it raises SIGSYS and ends
		// the process. Evidence: contributor observation on Android (tier 2,
		// not reproduced by us; Android's app seccomp policy is not public
		// API).
		// Only active when host_platform_is_android(); other hosts forward
		// the call and get the kernel's own answer.
		// Test: sethostname-unprivileged-eperm.c (pins the unchanged result
		// for an unprivileged caller on a normal host; the Android branch
		// itself cannot be exercised off Android).
		if (host_platform_is_android())
			rv = -EPERM;
		else
		{
			rv = LINUX_SYSCALL(__NR_sethostname, _new, newlen);
			if (rv < 0)
				rv = errno_linux_to_bsd(rv);
		}
	}
	
	return rv;
}

sysctl_handler(handle_domainname)
{
	int rv = 0;
	
	need_uname();
	copyout_string_truncated(lu.domainname, (char*) old, oldlen);
	
	if (_new && newlen > 0)
	{
		// QUIRK: as for handle_hostname above: EPERM on Android without
		// calling setdomainname, which raises SIGSYS there as well. Evidence:
		// tier 2, same observation. Not active on other hosts.
		if (host_platform_is_android())
			rv = -EPERM;
		else
		{
			rv = LINUX_SYSCALL(__NR_setdomainname, _new, newlen);
			if (rv < 0)
				rv = errno_linux_to_bsd(rv);
		}
	}
	
	return rv;
}

static int read_process_ceiling(const char* path, int fallback)
{
	char buf[16];
	int fd = sys_open_nocancel(path, BSD_O_RDONLY, 0);
	if (fd < 0)
		return fallback;

	int length = sys_read_nocancel(fd, buf, sizeof(buf) - 1);
	close_internal(fd);
	if (length <= 0)
		return fallback;

	buf[length] = '\0';
	int value = __simple_atoi(buf, NULL);
	return value > 0 ? value : fallback;
}

sysctl_handler(handle_maxproc)
{
	if (!oldlen)
		return -EINVAL;
	if (old != NULL)
		*(int*)old = read_process_ceiling("/proc/sys/kernel/pid_max", 1024);
	*oldlen = sizeof(int);
	return 0;
}

sysctl_handler(handle_maxprocperuid)
{
	if (_new != NULL)
		return -EPERM;
	if (!oldlen)
		return -EINVAL;
	if (old == NULL)
	{
		*oldlen = sizeof(int);
		return 0;
	}
	if (*oldlen < sizeof(int))
	{
		*oldlen = 0;
		return -ENOMEM;
	}

	struct xnu_rlimit limit;
	long result = sys_getrlimit(BSD_RLIMIT_NPROC, &limit);
	if (result < 0)
		return result;

	// Report the available host ceiling independently of the caller's
	// configurable soft limit, as a kernel-wide query does on macOS.
	int ceiling = read_process_ceiling("/proc/sys/kernel/pid_max", __INT_MAX__);
	int threads = read_process_ceiling("/proc/sys/kernel/threads-max", ceiling);
	if (threads < ceiling)
		ceiling = threads;
	if (limit.rlim_max < (unsigned long long)ceiling)
		ceiling = (int)limit.rlim_max;

	*(int*)old = ceiling;
	*oldlen = sizeof(int);
	return 0;
}

// a fixed int that cannot be set
static long copyout_int(int value, void* old, unsigned long* oldlen, const void* _new)
{
	if (_new != NULL)
		return -EPERM;
	if (!oldlen)
		return -EINVAL;
	if (old != NULL)
	{
		if (*oldlen < sizeof(int))
			return -ENOMEM;
		*(int*) old = value;
	}
	*oldlen = sizeof(int);
	return 0;
}

sysctl_handler(handle_num_taskthreads)
{
	return copyout_int(NUM_TASKTHREADS, old, oldlen, _new);
}

sysctl_handler(handle_wq_max_threads)
{
	return copyout_int(WQ_MAX_THREADS, old, oldlen, _new);
}

sysctl_handler(handle_wq_max_constrained_threads)
{
	return copyout_int(WQ_MAX_CONSTRAINED, old, oldlen, _new);
}

sysctl_handler(handle_netboot)
{
	int* ovalue = (int*) old;
	if (!oldlen)
		return -EINVAL;

	if (*oldlen >= sizeof(int))
		*ovalue = 0;
	*oldlen = sizeof(int);

	return 0;
}

sysctl_handler(handle_safeboot)
{
	int* ovalue = (int*) old;
	if (!oldlen)
		return -EINVAL;

	if (*oldlen >= sizeof(int))
		*ovalue = 0;
	*oldlen = sizeof(int);

	return 0;
}

sysctl_handler(handle_sysv_semmns)
{
	int* ovalue = (int*) old;
	if (!oldlen)
		return -EINVAL;
	if (*oldlen >= sizeof(int))
		*ovalue = -1;
	*oldlen = sizeof(int);
	return 0;
}

sysctl_handler(handle_usrstack32)
{
	unsigned int* ovalue = (unsigned int*) old;
	if (ovalue)
		*ovalue = __darling_thread_get_stack();
	*oldlen = sizeof(*ovalue);
	return 0;
}

sysctl_handler(handle_usrstack64)
{
	unsigned long long* ovalue = (unsigned long long*) old;
	if (ovalue)
		*ovalue = __darling_thread_get_stack();
	*oldlen = sizeof(*ovalue);
	return 0;
}

static sysctl_handler(handle_osproductversion) {
	const char* s = EMULATED_OSPRODUCTVERSION;
	const dserver_platform_identity_t* identity = platform_identity();
	if (identity != NULL && identity->os_product_version[0] != '\0')
		s = identity->os_product_version;

	return copyout_string(s, (char*)old, oldlen);
}

// The iOSSupportVersion of SystemVersion.plist, which the build fills with the product version. macOS 26.7.3 answers
// "26.7" for release 26.7.3 (major.minor); macOS 10.14.4, which has no iOS support, has no such sysctl (ENOENT).
// Versions 10.x are answered like that.
static sysctl_handler(handle_iossupportversion) {
	const char* s = EMULATED_OSPRODUCTVERSION;
	const dserver_platform_identity_t* identity = platform_identity();
	if (identity != NULL && identity->os_product_version[0] != '\0')
		s = identity->os_product_version;

	if (s[0] == '1' && s[1] == '0' && s[2] == '.')
		return -ENOENT;

	char version[32];
	int dots = 0;
	unsigned int len = 0;

	// major.minor
	while (len < sizeof(version) - 1 && s[len] != '\0' && !(s[len] == '.' && ++dots == 2))
	{
		version[len] = s[len];
		len++;
	}
	version[len] = '\0';

	return copyout_string(version, (char*)old, oldlen);
}

// Apple no longer changes this value
// https://lists.apple.com/archives/darwin-dev/2005/Jul/msg00029.html
#define EMULATED_OSREVISION 199506

static sysctl_handler(handle_osrevision) {
	int* ovalue = (int*)old;
	if (ovalue)
		*ovalue = EMULATED_OSREVISION;
	*oldlen = sizeof(*ovalue);
	return 0;
}

// Whether the kernel runs in the secure (restricted) mode; 0 on a normal
// Mac, and read-only. Libc's opendir() reads it to decide how to handle
// union mounts.
static sysctl_handler(handle_secure_kernel)
{
	if (_new)
		return -EPERM;
	if (!oldlen)
		return -EINVAL;
	if (old == NULL)
	{
		*oldlen = sizeof(int);
		return 0;
	}
	if (*oldlen < sizeof(int))
		return -ENOMEM;

	*(int*) old = 0;
	*oldlen = sizeof(int);
  
  return 0;
}

// Whether the system runs under a hypervisor: 1 if so, 0 on bare metal (and
// on architectures without a way to tell); read-only. On x86 this is the
// hypervisor-present bit (CPUID leaf 1, ECX bit 31).
static sysctl_handler(handle_hv_vmm_present)
{
	int present = 0;

	if (_new)
		return -EPERM;
	if (!oldlen)
		return -EINVAL;
	if (old == NULL)
	{
		*oldlen = sizeof(int);
		return 0;
	}
	if (*oldlen < sizeof(int))
		return -ENOMEM;

#if defined(__i386__) || defined(__x86_64__)
	unsigned int eax = 1, ebx, ecx = 0, edx;
	__asm__ volatile ("cpuid" : "+a" (eax), "=b" (ebx), "+c" (ecx), "=d" (edx));
	present = (ecx >> 31) & 1;
#endif

	*(int*) old = present;
	*oldlen = sizeof(int);
	return 0;
}

static sysctl_handler(handle_memorystatus_level) {
	if (_new != NULL || newlen != 0)
		return -EPERM;
	if (!oldlen)
		return -EINVAL;
	sysctl_handle_size(sizeof(int));
	return _sysctl_memorystatus_level((int*)old);
}
// Darling has no XNU per-task physical footprint limit. XNU reports zero
// when that limit is disabled.
static sysctl_handler(handle_max_task_pmem)
{
	const int limit_mb = 0;

	if (_new != NULL || newlen != 0)
		return -EPERM;
	if (oldlen == NULL)
		return old == NULL ? 0 : -ENOMEM;
	if (old != NULL) {
		if (*oldlen < sizeof(limit_mb)) {
			*oldlen = 0;
			return -ENOMEM;
		}
		memcpy(old, &limit_mb, sizeof(limit_mb));
	}
	*oldlen = sizeof(limit_mb);
	return 0;
}

// Linux's fs.file-max does not fit in an int and is no useful limit for
// a guest; report macOS's value for a machine with little memory.
static sysctl_handler(handle_maxfiles) {
	sysctl_handle_size(sizeof(int));
	*((int*) old) = 49152;
	return 0;
}

// The most a guest's RLIMIT_NOFILE can be raised to (see nofile_limit.c).
static sysctl_handler(handle_maxfilesperproc) {
	sysctl_handle_size(sizeof(int));
	*((int*) old) = DARWIN_OPEN_MAX;
	return 0;
}

// Open files in the system: the first field of /proc/sys/fs/file-nr.
static sysctl_handler(handle_num_files) {
	char buf[64];

	sysctl_handle_size(sizeof(int));
	if (!read_string("/proc/sys/fs/file-nr", buf, sizeof(buf)))
		return -ENOENT;
	*((int*) old) = (int) __simple_atoi(buf, NULL);
	return 0;
}

// QUIRK: kern.osvariant_status and kern.osreleasetype are not documented. Observed by black-box
// reads (tier 2): on macOS 26.7.3 (25G342, x86_64) osvariant_status is the 8-byte quad
// 0x70010000f388828a and osreleasetype is the string "User"; on macOS 10.14.4 osvariant_status is
// 0x70000000f000028a. We report the macOS 26.7.3 value, whose two-bit slots libdarwin reads with
// status2bool().
// Test: guest test sysctl_osvariant_procs (expects exactly 0x70010000f388828a and "User").
static sysctl_handler(handle_osvariant_status)
{
	sysctl_handle_size(sizeof(unsigned long long));
	*((unsigned long long*) old) = 0x70010000f388828aULL;
	return 0;
}

static sysctl_handler(handle_osreleasetype)
{
	copyout_string("User", (char*) old, oldlen);
	return 0;
}

// kern.bootargs: the boot arguments of the running kernel. XNU registers it as an OID_AUTO node
// (bsd/kern/kern_sysctl.c: SYSCTL_PROC(_kern, OID_AUTO, bootargs, ...)), so it is reached by name, and a
// process that checks them (or archives them in a crash report) gets an empty string rather than ENOENT
// under Darling, where the container is started without boot arguments.
static sysctl_handler(handle_bootargs)
{
	copyout_string("", (char*) old, oldlen);
	return 0;
}

// The Darwin boot UUID identifies the running kernel, like kern.boottime.
// Ported from x86sim/darling-xnu e3f6bab52aa31878aa9e883ff37b8813dbcbc435.
static sysctl_handler(handle_bootsessionuuid)
{
	char uuid[38];

	if (_new != NULL || newlen != 0)
		return -EPERM;
	if (!read_string("/proc/sys/kernel/random/boot_id", uuid, sizeof(uuid)))
		return -ENOENT;

	size_t length = strlen(uuid);
	if (length > 0 && uuid[length - 1] == '\n')
		uuid[--length] = '\0';
	if (length != 36)
		return -EINVAL;

	if (old != NULL && (oldlen == NULL || *oldlen < length + 1)) {
		if (oldlen != NULL)
			*oldlen = 0;
		return -ENOMEM;
	}

	for (size_t i = 0; i < length; i++) {
		if (uuid[i] >= 'a' && uuid[i] <= 'f')
			uuid[i] += 'A' - 'a';
	}
	return copyout_string(uuid, (char*)old, oldlen);
}
