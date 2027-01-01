#include <darling/emulation/common/string.h>
#include <darling/emulation/xnu_syscall/bsd/impl/misc/proc_info.h>

#define PRIVATE 1

#include <sys/errno.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <netinet/in.h>
#include <sys/proc_info.h>
#include <mach/vm_prot.h>
#include <stdbool.h>
#include <sys/proc.h>
#include <sys/resource.h>
#include <sys/sysctl.h>
#include <stddef.h>

#include <darling/emulation/common/base.h>
#include <darling/emulation/conversion/dirent/getdirentries.h>
#include <darling/emulation/conversion/errno.h>
#include <darling/emulation/conversion/fcntl/open.h>
#include <darling/emulation/linux_premigration/linux-syscalls/linux.h>
#include <darling/emulation/xnu_syscall/bsd/impl/dirent/getdirentries.h>
#include <darling/emulation/linux_premigration/ext/syslog.h>
#include <darling/emulation/xnu_syscall/bsd/impl/fcntl/open.h>
#include <darling/emulation/xnu_syscall/bsd/impl/unistd/close.h>
#include <darling/emulation/xnu_syscall/bsd/impl/unistd/read.h>
#include <darling/emulation/xnu_syscall/bsd/impl/unistd/readlink.h>
#include <darling/emulation/xnu_syscall/bsd/impl/unistd/getuid.h>
#include <darling/emulation/xnu_syscall/bsd/impl/unistd/getgid.h>
#include <darling/emulation/xnu_syscall/bsd/impl/unistd/getpid.h>
#include <darling/emulation/xnu_syscall/bsd/impl/stat/stat.h>
#include <darling/emulation/common/simple.h>
#include <darling/emulation/xnu_syscall/bsd/impl/signal/kill.h>
#include <darling/emulation/xnu_syscall/bsd/impl/misc/csops.h>
#include <sys/signal.h>
#include <darling/emulation/xnu_syscall/bsd/helper/misc/readline.h>
#include <darling/emulation/linux_premigration/elfcalls_wrapper.h>
#include <darling/emulation/linux_premigration/vchroot_expand.h>
#include <darling/emulation/xnu_syscall/bsd/helper/misc/sysctl_proc.h>
#include <darling/emulation/xnu_syscall/mach/impl/mach_time.h>
#include <darling/emulation/linux_premigration/elfcalls_wrapper.h>
#include <darling/emulation/xnu_syscall/bsd/helper/misc/readline.h>
#include <darling/emulation/conversion/common_at.h>
#include <darling/emulation/conversion/stat/common.h>
#include <darling/emulation/conversion/duct_errno.h>

#include <darlingserver/rpc.h>

// __proc_info() call numbers of the audit token signals, which <sys/proc_info.h> here does not have yet
#ifndef PROC_INFO_CALL_SIGNAL_AUDITTOKEN
#define PROC_INFO_CALL_SIGNAL_AUDITTOKEN    0x11
#define PROC_INFO_CALL_TERMINATE_AUDITTOKEN 0x12
#endif

#define LINUX_PR_SET_NAME 15

// glibc bits/confname.h, for native_sysconf()
#define LINUX_SC_CLK_TCK 2
#define LINUX_SC_PAGESIZE 30

// Linux uapi/linux/time.h
#define LINUX_CLOCK_BOOTTIME 7

static long _proc_pidinfo(int32_t pid, uint32_t flavor, uint64_t arg, void* buffer, int32_t bufsize);
static long _proc_pidinfo_pidrusage(int32_t pid, uint32_t flavor, void* buffer, int32_t bufsize);
static long _proc_pidinfo_vnodepathinfo(int32_t pid, void* buffer, int32_t bufsize);
static long _proc_pidfdinfo(int32_t pid, uint32_t flavor, int fd, void* buffer, int32_t bufsize);
static long _proc_pidinfo_listfds(int32_t pid, void* buffer, int32_t bufsize);
static long _proc_listpids(uint32_t type, uint32_t typeinfo, void* buffer, int32_t bufsize);
static long _proc_signal_audittoken(const audit_token_t* token, int32_t size, int sig);
static long _proc_terminate_audittoken(const audit_token_t* token, int32_t size);

extern __SIZE_TYPE__ strlen(const char *s);
extern void *memset(void *s, int c, __SIZE_TYPE__ n);
extern void *memcpy(void *dest, const void *src, __SIZE_TYPE__ n);
extern char *strcpy(char *dest, const char *src);
extern char *strncpy(char *dest, const char *src, __SIZE_TYPE__ n);
extern int strncmp (const char * str1, const char * str2, __SIZE_TYPE__ num);
extern char *strchr(char *str, int character);
extern char* strstr(const char* s, const char* find);
extern void* malloc(__SIZE_TYPE__ len);
extern void free(void* ptr);
extern int _sysctl_proc(int what, int flag, struct kinfo_proc* out, unsigned long* buflen);

long sys_proc_info(uint32_t callnum, int32_t pid, uint32_t flavor,
		uint64_t arg, void* buffer, int32_t bufsize)
{
	switch (callnum)
	{
		case 4: // proc_kmsgbuf
		{
			int ret;

			ret = __linux_syslog(SYSLOG_ACTION_READ_ALL, (char*) buffer,
					bufsize);
			if (ret < 0)
				return errno_linux_to_bsd(ret);

			return ret;
		}
		case 5: // proc_setthreadname
		{
			if (flavor == 2 /*PROC_SELFSET_THREADNAME*/)
			{
				// the calling thread's name, of `bufsize` bytes without a NUL
				if (pid != sys_getpid())
					return -EINVAL;
				if ((uint32_t)bufsize > MAXTHREADNAMESIZE - 1)
					return -ENAMETOOLONG;

				int ret = dserver_rpc_set_thread_name(buffer, bufsize);
				if (ret < 0)
					return errno_linux_to_bsd(ret);

				// for the tools of the host; Linux keeps 15 characters
				char linux_name[16] = { 0 };
				memcpy(linux_name, buffer, bufsize < 15 ? bufsize : 15);
				LINUX_SYSCALL(__NR_prctl, LINUX_PR_SET_NAME, linux_name, 0UL, 0UL, 0UL);
				return 0;
			}
			else
				return 0; // PROC_SELFSET_PCONTROL (1)
		}
		case 8: // dirtycontrol
			return 0;
		case PROC_INFO_CALL_PIDRUSAGE: // 9: proc_pidrusage
			return _proc_pidinfo_pidrusage(pid, flavor, buffer, bufsize);
		case 2: // proc_pidinfo
			return _proc_pidinfo(pid, flavor, arg, buffer, bufsize);
		case 1: // proc_listpids
			// `pid` carries the type, `flavor` the typeinfo (pgid, ppid, uid...)
			return _proc_listpids(pid, flavor, buffer, bufsize);
		case 7: // PROC_INFO_CALL_TERMINATE: proc_terminate
		{
			// proc_terminate(): libproc reports the signal that was sent. XNU sends SIGKILL to a clean
			// dirty-tracked process and SIGTERM otherwise; Darling has no dirty tracking, so every target is
			// treated as dirty-tracking-less and gets SIGTERM. macOS refuses the caller's own pid with EPERM and
			// reports an unknown pid as ESRCH.
			if (pid <= 0 || pid == (int)sys_getpid())
				return -EPERM;
			int sig = SIGTERM;
			long r = sys_kill(pid, sig, 1);
			if (r < 0)
				return r;
			return sig;
		}
		case PROC_INFO_CALL_SIGNAL_AUDITTOKEN: // `flavor` is the signal
			return _proc_signal_audittoken(buffer, bufsize, (int) flavor);
		case PROC_INFO_CALL_TERMINATE_AUDITTOKEN:
			return _proc_terminate_audittoken(buffer, bufsize);
		case 3: // proc_pidfdinfo
			return _proc_pidfdinfo(pid, flavor, (int) arg, buffer, bufsize);
		default:
			__simple_fprintf(2, "sys_proc_info(): Unsupported callnum: %d\n",
					callnum);
			return -ENOTSUP;
	}
}

// 0 when `pid` is a live process whose pid version is `version`, which changes when
// a pid is reused; -ESRCH otherwise.
static long _check_pid_version(int pid, uint32_t version)
{
	dserver_cs_state_t state;

	// darlingserver takes 0 for the calling process
	if (pid <= 0 || version == 0 || cs_get_state(pid == (int)sys_getpid() ? 0 : pid, &state) != 0)
		return -ESRCH;

	return state.audit_pidversion == version ? 0 : -ESRCH;
}

// Sends `sig` to the process the token names. The pidfd is taken before the version
// is checked, so a pid that is reused in between is never signalled.
static long _signal_token_process(const audit_token_t* token, int sig)
{
	int pid = (int) token->val[5];
	long ret;

	if (pid <= 0)
		return -ESRCH;

	int pidfd = LINUX_SYSCALL(__NR_pidfd_open, pid, 0);
	if (pidfd < 0 && errno_linux_to_bsd(pidfd) != -ENOSYS)
		return -ESRCH;

	ret = _check_pid_version(pid, token->val[7]);
	if (ret == 0)
		ret = pidfd < 0 ? sys_kill(pid, sig, 1) : sys_pidfd_kill(pidfd, pid, sig);

	if (pidfd >= 0)
		close_internal(pidfd);
	return ret;
}

static long _proc_signal_audittoken(const audit_token_t* token, int32_t size, int sig)
{
	if (token == NULL || size != sizeof(*token))
		return -EINVAL;
	// unlike kill(), no signal 0
	if (sig <= 0 || sig >= NSIG)
		return -EINVAL;

	return _signal_token_process(token, sig);
}

static long _proc_terminate_audittoken(const audit_token_t* token, int32_t size)
{
	if (token == NULL || size != sizeof(*token))
		return -EINVAL;
	if ((int) token->val[5] == (int)sys_getpid())
		return -EPERM;

	// SIGTERM, as for proc_terminate() above
	long ret = _signal_token_process(token, SIGTERM);
	return ret < 0 ? ret : SIGTERM;
}

// XNU's proc_listpids() (bsd/kern/proc_info.c), built on the /proc walk that
// sysctl(KERN_PROC_*) does, so both see the same processes.
static long _proc_listpids(uint32_t type, uint32_t typeinfo, void* buffer, int32_t bufsize)
{
	struct kinfo_proc* procs = NULL;
	unsigned long len = 0;
	int what, ret, tries, i, n;
	uint32_t count = 0, maxpids;

	// A NULL buffer asks for a size: XNU answers (nprocs + 20) pids for
	// every type, so that a fill right after it is unlikely to come up short.
	if (buffer == NULL)
	{
		ret = _sysctl_proc(KERN_PROC_ALL, 0, NULL, &len);
		if (ret < 0)
			return ret;
		return (len / sizeof(struct kinfo_proc) + 20) * sizeof(int);
	}

	if ((uint32_t) bufsize < sizeof(int))
		return -ENOMEM;
	maxpids = (uint32_t) bufsize / sizeof(int);

	switch (type)
	{
		case PROC_ALL_PIDS:
		case PROC_PPID_ONLY: // filtered below; sysctl has no parent filter
			what = KERN_PROC_ALL;
			break;
		case PROC_PGRP_ONLY:
			what = KERN_PROC_PGRP;
			break;
		case PROC_TTY_ONLY:
			what = KERN_PROC_TTY;
			break;
		case PROC_UID_ONLY:
			what = KERN_PROC_UID;
			break;
		case PROC_RUID_ONLY:
			what = KERN_PROC_RUID;
			break;
		default:
			// PROC_KDBG_ONLY: no process is kdebug-enabled here. XNU matches
			// nothing for unknown types either.
			return 0;
	}

	// Processes may appear between the size query and the fill; retry.
	for (tries = 0; ; tries++)
	{
		len = 0;
		ret = _sysctl_proc(what, typeinfo, NULL, &len);
		if (ret < 0)
			return ret;
		len += 20 * sizeof(struct kinfo_proc);
		procs = (struct kinfo_proc*) malloc(len);
		if (procs == NULL)
			return -ENOMEM;
		ret = _sysctl_proc(what, typeinfo, procs, &len);
		if (ret != -ENOMEM || tries == 2)
			break;
		free(procs);
	}
	if (ret < 0)
	{
		free(procs);
		return ret;
	}

	n = len / sizeof(struct kinfo_proc);
	for (i = 0; i < n && count < maxpids; i++)
	{
		if (type == PROC_PPID_ONLY && procs[i].kp_eproc.e_ppid != (pid_t) typeinfo)
			continue;
		((int*) buffer)[count++] = procs[i].kp_proc.p_pid;
	}

	free(procs);
	return count * sizeof(int);
}

static bool parse_smaps_firstline(
	const char* line,
	uint64_t* pri_address,
	uint64_t* pri_size,
	uint32_t* pri_protection,
	uint32_t* pri_share_mode,
	uint64_t* pri_offset,
	uint32_t* vst_dev,
	uint64_t* vst_ino,
	const char** name
);
static long _proc_pidinfo_regionpathinfo(int32_t pid, uint64_t arg, void* buffer, int32_t bufsize, bool only_vnodes);
static long _proc_pidinfo_shortbsdinfo(int32_t pid, void* buffer, int32_t bufsize);
static long _proc_pidonfo_uniqinfo(int32_t pid, void* buffer, int32_t bufsize);
static long _proc_pidinfo_tbsdinfo(int32_t pid, void* buffer, int32_t bufsize);
static long _proc_pidinfo_pidthreadinfo(int32_t pid, uint64_t thread, bool by_id, void* buffer, int32_t bufsize);
static long _proc_pidinfo_pathinfo(int32_t pid, void* buffer, int32_t bufsize);
static long _proc_pidinfo_regionpath(int32_t pid, uint64_t arg, void* buffer, int32_t buffer_size);
static long _proc_pidinfo_taskinfo(int32_t pid, void* buffer, int32_t bufsize);
static long _proc_pidinfo_taskallinfo(int32_t pid, void* buffer, int32_t bufsize);
static long _proc_pidinfo_listthreads(int32_t pid, void* buffer, int32_t bufsize);

long _proc_pidinfo(int32_t pid, uint32_t flavor, uint64_t arg, void* buffer, int32_t bufsize)
{
	switch (flavor)
	{
		// arg is a memory location we want to know about
		// We return information on the mapping where the address belongs or any following mapping
		// Then we return -ESRCH.
		// Usage example: https://github.com/fhunleth/android_external_lsof/blob/master/dialects/darwin/libproc/dproc.c
		case PROC_PIDREGIONPATHINFO:
		{
			return _proc_pidinfo_regionpathinfo(pid, arg, buffer, bufsize, false);
		}
		case PROC_PIDREGIONPATHINFO2:
		{
			// Darwin's ...INFO2 answers only regions backed by a vnode.
			return _proc_pidinfo_regionpathinfo(pid, arg, buffer, bufsize, true);
		}
		case PROC_PIDT_SHORTBSDINFO:
		{
			return _proc_pidinfo_shortbsdinfo(pid, buffer, bufsize);
		}
		case PROC_PIDUNIQIDENTIFIERINFO:
		{
			return _proc_pidonfo_uniqinfo(pid, buffer, bufsize);
		}
		case PROC_PIDPLATFORMINFO:
		{
			if (bufsize < (int32_t)PROC_PIDPLATFORMINFO_SIZE)
				return -ENOMEM;
			int ret = dserver_rpc_get_executable_platform(pid, buffer);
			if (ret < 0)
				return errno_linux_to_bsd(ret);
			return PROC_PIDPLATFORMINFO_SIZE;
		}
		case PROC_PIDTBSDINFO:
		{
			return _proc_pidinfo_tbsdinfo(pid, buffer, bufsize);
		}
		case PROC_PIDT_BSDINFOWITHUNIQID:
		{
			struct proc_bsdinfowithuniqid info = {0};
			if (bufsize < (int32_t)sizeof(info))
				return -ENOMEM;
			if (buffer == NULL)
				return -EFAULT;

			long result = _proc_pidinfo_tbsdinfo(pid, &info.pbsd, sizeof(info.pbsd));
			if (result < 0)
				return result;
			result = _proc_pidonfo_uniqinfo(pid, &info.p_uniqidentifier, sizeof(info.p_uniqidentifier));
			if (result < 0)
				return result;

			memcpy(buffer, &info, sizeof(info));
			return sizeof(info);
		}
		case PROC_PIDTHREADINFO:
		{
			return _proc_pidinfo_pidthreadinfo(pid, arg, false, buffer, bufsize);
		}
		case PROC_PIDTHREADID64INFO:
		{
			return _proc_pidinfo_pidthreadinfo(pid, arg, true, buffer, bufsize);
		}
		case PROC_PIDPATHINFO:
		{
			return _proc_pidinfo_pathinfo(pid, buffer, bufsize);
		}
		case PROC_PIDREGIONPATH:
		{
			return _proc_pidinfo_regionpath(pid, arg, buffer, bufsize);
		}
		case PROC_PIDTASKINFO:
		{
			return _proc_pidinfo_taskinfo(pid, buffer, bufsize);
		}
		case PROC_PIDTASKALLINFO:
		{
			return _proc_pidinfo_taskallinfo(pid, buffer, bufsize);
		}
		case PROC_PIDLISTTHREADS:
		{
			return _proc_pidinfo_listthreads(pid, buffer, bufsize);
		}
		case PROC_PIDVNODEPATHINFO:
		{
			return _proc_pidinfo_vnodepathinfo(pid, buffer, bufsize);
		}
		case PROC_PIDLISTFDS:
		{
			return _proc_pidinfo_listfds(pid, buffer, bufsize);
		}
		case PROC_PIDLISTFILEPORTS:
		{
			// Linux has no fileports, so the list is always empty.
			return 0;
		}
		default:
		{
			// Unknown flavors fail with EINVAL, silently (see _proc_pidfdinfo).
			return -EINVAL;
		}
	}
}

static long _proc_pidonfo_uniqinfo(int32_t pid, void* buffer, int32_t bufsize)
{
#ifndef VARIANT_DYLD
	struct proc_uniqidentifierinfo info = {0};

	if (bufsize < (int32_t)sizeof(info))
		return -ENOMEM;
	if (!buffer)
		return -EFAULT;

	// Use the process identity that darlingserver records in the task's audit token.
	int ret = dserver_rpc_get_process_unique_identifiers(pid, info.p_uuid,
		&info.p_uniqueid, &info.p_puniqueid, &info.p_idversion);
	if (ret != 0)
		return errno_linux_to_bsd(ret);

	memcpy(buffer, &info, sizeof(info));
	return sizeof(info);
#else
	return -ENOTSUP;
#endif
}

static long _proc_pidinfo_tbsdinfo(int32_t pid, void* buffer, int32_t bufsize)
{
	struct proc_bsdinfo* info = (struct proc_bsdinfo*) buffer;

	if (bufsize < sizeof(*info))
		return -ENOMEM;

	struct proc_bsdshortinfo shortinfo;
	int err = _proc_pidinfo_shortbsdinfo(pid, &shortinfo, sizeof(shortinfo));

	if (err < 0)
		return err;

	memset(info, 0, sizeof(*info));
	info->pbi_flags = shortinfo.pbsi_flags;
	info->pbi_status = shortinfo.pbsi_status;
	// info->pbi_xstatus
	info->pbi_pid = shortinfo.pbsi_pid;
	info->pbi_ppid = shortinfo.pbsi_ppid;

	// Callers size their PROC_PIDLISTFDS buffer from pbi_nfiles, so report how many descriptors are open.
	long fdbytes = _proc_pidinfo_listfds(pid, NULL, 0);
	if (fdbytes > 0)
		info->pbi_nfiles = fdbytes / sizeof(struct proc_fdinfo);

	info->pbi_uid = shortinfo.pbsi_uid;
	info->pbi_gid = shortinfo.pbsi_gid;
	info->pbi_ruid = shortinfo.pbsi_ruid;
	info->pbi_rgid = shortinfo.pbsi_rgid;
	info->pbi_svuid = shortinfo.pbsi_svuid;
	info->pbi_svgid = shortinfo.pbsi_svgid;
	info->pbi_pgid = shortinfo.pbsi_pgid;

	char path[64], stat[4096];
	char *statptr;
	const char* elem;

	__simple_sprintf(path, "/proc/%d/stat", pid);
	if (!read_string(path, stat, sizeof(stat)))
		return -ESRCH;

#define READELEM() elem = next_stat_elem(&statptr); if (!elem) goto reterr

	statptr = stat;
	skip_stat_elems(&statptr, 18); // skip until ppid

	READELEM();
	info->pbi_nice = elem[0] == '-' ? -__simple_atoi(elem + 1, NULL) : __simple_atoi(elem, NULL);

	skip_stat_elems(&statptr, 2); // skip until starttime
	READELEM();

	uint64_t starttime = __simple_atoi(elem, NULL);

	uint64_t start_sec, start_usec;
	if (!proc_start_time(starttime, &start_sec, &start_usec))
		return -ESRCH;

	info->pbi_start_tvsec = start_sec;
	info->pbi_start_tvusec = start_usec;

	memcpy(info->pbi_comm, shortinfo.pbsi_comm, sizeof(info->pbi_comm));
	// pbi_name holds the full basename (up to 2 * MAXCOMLEN - 1 characters), which
	// proc_name() prefers over pbi_comm
	darling_process_name(pid, info->pbi_name, sizeof(info->pbi_name));

	return sizeof(struct proc_bsdinfo);
reterr:
	return -EINVAL;
}

// `thread` is the handle of the thread, or its ID if `by_id`
static long _proc_pidinfo_pidthreadinfo(int32_t pid, uint64_t thread, bool by_id, void* buffer, int32_t bufsize)
{
	struct proc_threadinfo info = { 0 };
	int ret;

	if (bufsize < (int32_t)sizeof(info))
		return -ENOMEM;
	if (buffer == NULL)
		return -EFAULT;

	ret = dserver_rpc_proc_thread_info(pid, thread, by_id, info.pth_name, &info.pth_user_time, &info.pth_system_time,
		&info.pth_policy, &info.pth_run_state, &info.pth_curpri, &info.pth_priority, &info.pth_maxpriority);
	if (ret < 0)
		return errno_linux_to_bsd(ret);

	memcpy(buffer, &info, sizeof(info));
	return sizeof(info);
}

static long _proc_pidinfo_shortbsdinfo(int32_t pid, void* buffer, int32_t bufsize)
{
	char path[64], stat[1024];
	char *statptr;
	const char* elem;
	int uid, gid;

	struct proc_bsdshortinfo* info = (struct proc_bsdshortinfo*) buffer;
	if (bufsize < sizeof(*info))
		return -ENOMEM;

	memset(buffer, 0, bufsize);

	__simple_sprintf(path, "/proc/%d/stat", pid);
	if (!read_string(path, stat, sizeof(stat)))
		return -ESRCH;

	info->pbsi_pid = pid;

	statptr = stat;
	skip_stat_elems(&statptr, 1); // skip pid

#define READELEM() elem = next_stat_elem(&statptr); if (!elem) goto reterr

	// comm
	READELEM();
	// the executable's basename, keeping MAXCOMLEN - 1 characters
	if (!darling_process_name(pid, info->pbsi_comm, sizeof(info->pbsi_comm)))
		strncpy(info->pbsi_comm, elem, sizeof(info->pbsi_comm));

	// process state
	READELEM();
	switch (*elem)
	{
		case 'R':
			info->pbsi_status = SRUN;
			break;
		case 'S':
		case 'D':
			info->pbsi_status = SSLEEP;
			break;
		case 'T':
			info->pbsi_status = SSTOP;
			break;
		case 'Z':
			info->pbsi_status = SZOMB;
			break;
		default:
			info->pbsi_status = SSLEEP;
	}

	// ppid
	READELEM();
	info->pbsi_ppid = __simple_atoi(elem, NULL);

	// pgid
	READELEM();
	info->pbsi_pgid = __simple_atoi(elem, NULL);

	darling_process_uidgid(pid, &uid, &gid);
	info->pbsi_uid = info->pbsi_ruid = info->pbsi_svuid = uid;
	info->pbsi_gid = info->pbsi_rgid = info->pbsi_svgid = gid;

	// 32/64 bit detection
	bool is_64_bit;
	if (dserver_rpc_task_is_64_bit(pid, &is_64_bit) < 0) {
		is_64_bit = false;
	}
	// <sys/proc_info.h>: pbsi_flags carries PROC_FLAG_* values, and PROC_FLAG_LP64 (0x10) marks a 64-bit process.
	// P_LP64 (0x4) is a kernel p_flag bit, which a reader of pbsi_flags takes for PROC_FLAG_INEXIT.
	// Test: darling/tests/proc-info-lp64.c
	if (is_64_bit)
		info->pbsi_flags |= PROC_FLAG_LP64;

	return sizeof(*info);
reterr:
	return -EINVAL;
}

static long _proc_pidinfo_regionpath_setup(int32_t pid, struct rdline_buffer* buf) {
	char proc_path[50];
	int fd;

	__simple_sprintf(proc_path, "/proc/%d/maps", pid);
	fd = sys_open_nocancel(proc_path, BSD_O_RDONLY, 0);
	if (fd < 0)
		return fd;

	_readline_init(buf);
	return fd;
};

// maps names a mapped file by its host path; callers get the guest path, as from PROC_PIDPATHINFO.
// Names that are not paths ([stack], [heap]) are left alone, and so is a " (deleted)" suffix.
static int _proc_region_path(const char* line, const char* name, char* out, size_t size)
{
	struct vchroot_unexpand_args args;

	// a line filling the buffer was cut, and with a long prefix what is left of the path can still fit
	if (strlen(line) >= sizeof(((struct rdline_buffer*)0)->buffer) - 1)
		return -ENAMETOOLONG;

	if (name[0] == '/')
	{
		strcpy(args.path, name);
		int rv = vchroot_unexpand(&args);
		if (rv != 0)
			return rv;
		name = args.path;
	}
	if (strlen(name) >= size)
		return -ENAMETOOLONG;

	strcpy(out, name);
	return 0;
}

static long _proc_pidinfo_regionpathinfo(int32_t pid, uint64_t arg, void* buffer, int32_t bufsize, bool only_vnodes)
{
	struct rdline_buffer buf;
	int fd;
	const char* line;
	struct proc_regionwithpathinfo my_rpi;
	bool foundRegion = false;
	const char* name;
	int path_rv = 0;

	if (!buffer)
		return -EFAULT;
	if (bufsize < sizeof(my_rpi))
		return -ENOMEM;

	fd = _proc_pidinfo_regionpath_setup(pid, &buf);
	if (fd < 0)
		return fd;

	// there may be no mapping at all
	my_rpi.prp_vip.vip_path[0] = '\0';

	while ((line = _readline(fd, &buf)) != NULL)
	{
		// Searching for matching memory region.
		// This call returns true if we see the start of another mapping.
		if (parse_smaps_firstline(
			line,
			&my_rpi.prp_prinfo.pri_address,
			&my_rpi.prp_prinfo.pri_size,
			&my_rpi.prp_prinfo.pri_protection,
			&my_rpi.prp_prinfo.pri_share_mode,
			&my_rpi.prp_prinfo.pri_offset,
			&my_rpi.prp_vip.vip_vi.vi_stat.vst_dev,
			&my_rpi.prp_vip.vip_vi.vi_stat.vst_ino,
			&name
		))
		{
			if (only_vnodes)
			{
				// PROC_PIDREGIONPATHINFO2 answers the first region backed by a vnode (one that has
				// a path) that ends above the address: the one containing it, or else the next one.
				if (arg < (my_rpi.prp_prinfo.pri_address + my_rpi.prp_prinfo.pri_size) && name[0] == '/')
					foundRegion = true;
			}
			else if (arg >= my_rpi.prp_prinfo.pri_address && arg < (my_rpi.prp_prinfo.pri_address + my_rpi.prp_prinfo.pri_size))
			{
				foundRegion = true;
			}
			if (foundRegion)
			{
				path_rv = _proc_region_path(line, name, my_rpi.prp_vip.vip_path, sizeof(my_rpi.prp_vip.vip_path));
				break;
			}
		}
	}
	close_internal(fd);

	if (my_rpi.prp_vip.vip_path[0])
	{
		// TODO: Provide information in struct vinfo_stat
	}

	if (!foundRegion && only_vnodes)
	{
		// Darwin answers EINVAL when no vnode-backed region ends above the address
		// (observed on macOS 26.7.3 and 10.14.4); PROC_PIDREGIONPATHINFO keeps ESRCH.
		return -EINVAL;
	}

	if (path_rv != 0)
		return path_rv;

	memcpy(buffer, &my_rpi, sizeof(my_rpi));
	// proc_pidinfo returns the number of bytes it filled in
	return foundRegion ? (long) sizeof(my_rpi) : -ESRCH;
}

static long _proc_pidinfo_regionpath(int32_t pid, uint64_t arg, void* buffer, int32_t buffer_size) {
	// `_proc_pidinfo_regionpathinfo` is a glutton for stack space, due to the size of `struct proc_regioninfo`
	//
	// so rather than calling it and extracting the necessary information, it's better to have most of the common code
	// moved out and duplicate some minimal amounts of code for this function

	struct proc_regionpath my_rp;
	int fd;
	struct rdline_buffer readline_buffer;
	const char* line;
	bool found = false;
	const char* name;
	int path_rv = 0;

	if (!buffer)
		return -EFAULT;
	if (buffer_size < sizeof(my_rp))
		return -ENOMEM;

	fd = _proc_pidinfo_regionpath_setup(pid, &readline_buffer);
	if (fd < 0)
		return fd;

	// there may be no mapping at all
	my_rp.prpo_path[0] = '\0';

	while ((line = _readline(fd, &readline_buffer)) != NULL) {
		if (parse_smaps_firstline(
			line,
			&my_rp.prpo_addr,
			&my_rp.prpo_regionlength,
			NULL,
			NULL,
			NULL,
			NULL,
			NULL,
			&name
		)) {
			if (arg >= my_rp.prpo_addr && arg < (my_rp.prpo_addr + my_rp.prpo_regionlength)) {
				// XNU's proc_pidregionpath() answers EINVAL for a region with no vnode behind it
				if (name[0] == '/') {
					found = true;
					path_rv = _proc_region_path(line, name, my_rp.prpo_path, sizeof(my_rp.prpo_path));
				}
				break;
			}
		}
	}

	close_internal(fd);

	if (path_rv != 0)
		return path_rv;

	memcpy(buffer, &my_rp, sizeof(my_rp));
	return found ? strlen(my_rp.prpo_path) : -EINVAL;
};

// Parses line such as:
// 5568e1914000-5568e1915000 r--p 00024000 08:01 4861625                    /usr/bin/less
static bool parse_smaps_firstline(
	const char* line,
	uint64_t* pri_address,
	uint64_t* pri_size,
	uint32_t* pri_protection,
	uint32_t* pri_share_mode,
	uint64_t* pri_offset,
	uint32_t* vst_dev,
	uint64_t* vst_ino,
	const char** name
)
{
	const char* p;
	const char* minus = NULL;
	uint64_t backup_variable;

	if (!pri_address)
		pri_address = &backup_variable;

	// Read address range
	p = line;
	while (*p && *p != ' ')
	{
		if (*p == '-')
		{
			*pri_address = __simple_atoi16(line, NULL);
			minus = p;
		}
		p++;
	}
	if (!minus)
		return false; // this is a different line

	if (pri_size)
		*pri_size = __simple_atoi16(minus+1, NULL) - *pri_address;
	p++;

	// Now read protection
	if (pri_protection) {
		*pri_protection = 0;
		if (*p++ == 'r')
			*pri_protection |= VM_PROT_READ;
		if (*p++ == 'w')
			*pri_protection |= VM_PROT_WRITE;
		if (*p++ == 'x')
			*pri_protection |= VM_PROT_EXECUTE;
	} else {
		p += 3;
	}

	if (pri_share_mode) {
		if (*p++ == 'p') // COW/private
			*pri_share_mode = SM_PRIVATE;
		else
			*pri_share_mode = SM_SHARED;
	} else {
		p++;
	}
	p++; // space

	// Read file offset
	if (!pri_offset)
		pri_offset = &backup_variable;
	*pri_offset = __simple_atoi16(p, &p);
	p++;

	// Read device major:minor
	int maj, min;
	maj = (int) __simple_atoi16(p, &p);
	p++;
	min = (int) __simple_atoi16(p, &p);
	p++;
	if (vst_dev)
		*vst_dev = (maj << 8) | min;

	// Read inode
	if (!vst_ino)
		vst_ino = &backup_variable;
	*vst_ino = __simple_atoi(p, &p);

	// Read file name (may be empty)
	while (*p == ' ')
		p++;
	if (name)
		*name = p; // empty for a mapping without one

	return true;
}

// enum vtype in <sys/vnode.h>
enum { VNON, VREG, VDIR, VBLK, VCHR, VLNK, VSOCK, VFIFO };

// fi_type values (DTYPE_* in <sys/file_internal.h>)
#define DTYPE_VNODE 1

static int vnode_type_from_mode(unsigned int mode)
{
	switch (mode & S_IFMT)
	{
		case S_IFREG: return VREG;
		case S_IFDIR: return VDIR;
		case S_IFBLK: return VBLK;
		case S_IFCHR: return VCHR;
		case S_IFLNK: return VLNK;
		case S_IFSOCK: return VSOCK;
		case S_IFIFO: return VFIFO;
		default: return VNON;
	}
}

static long _proc_pidfdinfo_vnodepath(int32_t pid, int fd, void* buffer, int32_t bufsize)
{
	struct vnode_fdinfowithpath* info = (struct vnode_fdinfowithpath*) buffer;
	struct vchroot_expand_args procpath;
	struct vchroot_unexpand_args uargs;
	struct linux_stat st;
	int ret;

	if (bufsize < (int32_t) sizeof(*info))
		return -ENOMEM;

	// The host's /proc belongs to another PID namespace; resolve the path in
	// the prefix to reach its own procfs. The fd entry itself is a symlink and
	// must not be followed here.
	__simple_sprintf(procpath.path, "/proc/%d/fd/%d", pid, fd);
	procpath.flags = 0;
	procpath.dfd = LINUX_AT_FDCWD;
	ret = vchroot_expand(&procpath);
	if (ret < 0)
		return errno_linux_to_bsd(ret);

	ret = LINUX_SYSCALL(__NR_readlinkat, procpath.dfd, procpath.path, uargs.path, sizeof(uargs.path) - 1);
	if (ret < 0)
	{
		// Tell a missing process from a descriptor that is not open
		if (ret == -LINUX_ENOENT && LINUX_SYSCALL(__NR_kill, pid, 0) == -LINUX_ESRCH)
			return -ESRCH;
		return -EBADF;
	}
	uargs.path[ret] = '\0';

	// Sockets, pipes and other descriptors without a path are not vnodes
	if (uargs.path[0] != '/')
		return -EBADF;

#ifdef __NR_newfstatat
	ret = LINUX_SYSCALL(__NR_newfstatat, procpath.dfd, procpath.path, &st, 0);
#else
	ret = LINUX_SYSCALL(__NR_fstatat64, procpath.dfd, procpath.path, &st, 0);
#endif
	if (ret < 0)
		return errno_linux_to_bsd(ret);

	ret = vchroot_unexpand(&uargs);
	if (ret != 0)
		return ret;

	memset(info, 0, sizeof(*info));
	info->pfi.fi_type = DTYPE_VNODE;
	info->pvip.vip_vi.vi_type = vnode_type_from_mode(st.st_mode);
	info->pvip.vip_vi.vi_stat.vst_dev = st.st_dev;
	info->pvip.vip_vi.vi_stat.vst_ino = st.st_ino;
	info->pvip.vip_vi.vi_stat.vst_mode = st.st_mode;
	info->pvip.vip_vi.vi_stat.vst_nlink = st.st_nlink;
	info->pvip.vip_vi.vi_stat.vst_uid = st.st_uid;
	info->pvip.vip_vi.vi_stat.vst_gid = st.st_gid;
	info->pvip.vip_vi.vi_stat.vst_size = st.st_size;
	info->pvip.vip_vi.vi_stat.vst_blocks = st.st_blocks;
	info->pvip.vip_vi.vi_stat.vst_blksize = st.st_blksize;
	info->pvip.vip_vi.vi_stat.vst_rdev = st.st_rdev;
	strncpy(info->pvip.vip_path, uargs.path, sizeof(info->pvip.vip_path) - 1);

	return sizeof(*info);
}

// ---- Descriptor listing and per-descriptor info for sockets and pipes ----
//
// Descriptors are read from the target's /proc/<pid>/fd directory, the way
// the vnode path flavour does it. Sockets are matched by inode against the
// target's /proc/<pid>/net tables.

#define PROC_FREAD 0x1
#define PROC_FWRITE 0x2

// Not a PROX_FDTYPE_* value; keeps such descriptors out of the list
#define PROC_FDTYPE_OTHER 0x7fff

// Extra slots a size query adds so that a fill right after it is unlikely to
// come up short (same idea as proc_listpids())
#define PROC_FDLIST_SLACK 20

// Opens one of the target's /proc/<pid>/<sub> directories. Returns the
// Linux descriptor or a negative BSD errno: ESRCH when the process does not
// exist, EPERM when it may not be inspected.
static long _proc_pid_opendir(int32_t pid, const char* sub)
{
	struct vchroot_expand_args pp;
	int ret;

	if (pid < 0)
		return -ESRCH;
	if (pid == 0)
		return -EPERM;

	__simple_sprintf(pp.path, "/proc/%d/%s", pid, sub);
	pp.flags = 0;
	pp.dfd = LINUX_AT_FDCWD;
	ret = vchroot_expand(&pp);
	if (ret < 0)
		return errno_linux_to_bsd(ret);

	ret = LINUX_SYSCALL(__NR_openat, pp.dfd, pp.path,
			LINUX_O_RDONLY | LINUX_O_DIRECTORY | LINUX_O_CLOEXEC);
	if (ret < 0)
	{
		if (ret == -LINUX_ENOENT)
			return -ESRCH;
		if (ret == -LINUX_EACCES || ret == -LINUX_EPERM)
			return -EPERM;
		return errno_linux_to_bsd(ret);
	}
	return ret;
}

// Classifies a /proc/<pid>/fd link target. Returns a PROX_FDTYPE_* value, or
// PROC_FDTYPE_OTHER for descriptors that have no counterpart in the macOS
// list (event counters, timers, ...). *inode is set for sockets and pipes.
static int _proc_fdtype_from_target(const char* t, uint64_t* inode)
{
	*inode = 0;
	if (strncmp(t, "socket:[", 8) == 0)
	{
		*inode = __simple_atoi(t + 8, NULL);
		return PROX_FDTYPE_SOCKET;
	}
	if (strncmp(t, "pipe:[", 6) == 0)
	{
		*inode = __simple_atoi(t + 6, NULL);
		return PROX_FDTYPE_PIPE;
	}
	if (strncmp(t, "anon_inode:[eventpoll]", 22) == 0)
		return PROX_FDTYPE_KQUEUE;
	if (t[0] == '/')
		return PROX_FDTYPE_VNODE;
	return PROC_FDTYPE_OTHER;
}

static void _proc_fdname(char* name, int fd)
{
	__simple_sprintf(name, "%d", fd);
}

// Looks up one descriptor of a process. Returns its PROX_FDTYPE_* (or
// PROC_FDTYPE_OTHER) and fills `target` with the link text, or returns a negative BSD errno:
// ESRCH/EPERM for the process, EBADF for a descriptor that is not open.
// With dfd_out the /proc/<pid>/fd directory stays open for the caller.
static long _proc_fd_lookup(int32_t pid, int fd, char* target, int size,
		uint64_t* inode, int* dfd_out)
{
	char name[16];
	long dfd;
	int ret, type;

	dfd = _proc_pid_opendir(pid, "fd");
	if (dfd < 0)
		return dfd;
	if (fd < 0)
	{
		LINUX_SYSCALL(__NR_close, dfd);
		return -EBADF;
	}

	_proc_fdname(name, fd);
	ret = LINUX_SYSCALL(__NR_readlinkat, dfd, name, target, size - 1);
	if (ret < 0)
	{
		LINUX_SYSCALL(__NR_close, dfd);
		if (ret == -LINUX_ENOENT)
		{
			// The process may have exited since the directory was opened
			return (LINUX_SYSCALL(__NR_kill, pid, 0) == -LINUX_ESRCH) ? -ESRCH : -EBADF;
		}
		return errno_linux_to_bsd(ret);
	}
	target[ret] = '\0';
	type = _proc_fdtype_from_target(target, inode);

	if (dfd_out)
		*dfd_out = dfd;
	else
		LINUX_SYSCALL(__NR_close, dfd);
	return type;
}

// Returns PROC_FREAD/PROC_FWRITE bits from the descriptor's access mode
static int _proc_fd_access(int32_t pid, int fd)
{
	char name[16], text[256];
	long dfd;
	int f, n, i;
	unsigned long flags = 0;

	dfd = _proc_pid_opendir(pid, "fdinfo");
	if (dfd < 0)
		return PROC_FREAD | PROC_FWRITE;
	_proc_fdname(name, fd);
	f = LINUX_SYSCALL(__NR_openat, dfd, name, LINUX_O_RDONLY | LINUX_O_CLOEXEC);
	LINUX_SYSCALL(__NR_close, dfd);
	if (f < 0)
		return PROC_FREAD | PROC_FWRITE;
	n = LINUX_SYSCALL(__NR_read, f, text, sizeof(text) - 1);
	LINUX_SYSCALL(__NR_close, f);
	if (n <= 0)
		return PROC_FREAD | PROC_FWRITE;
	text[n] = '\0';

	for (i = 0; i + 6 <= n; i++)
	{
		if (strncmp(text + i, "flags:", 6) == 0)
		{
			const char* p = text + i + 6;
			while (*p == ' ' || *p == '\t')
				p++;
			while (*p >= '0' && *p <= '7')
				flags = flags * 8 + (*p++ - '0');
			break;
		}
	}
	switch (flags & 3)
	{
		case LINUX_O_WRONLY: return PROC_FWRITE;
		case LINUX_O_RDWR: return PROC_FREAD | PROC_FWRITE;
		default: return PROC_FREAD;
	}
}

static long _proc_pidinfo_listfds(int32_t pid, void* buffer, int32_t bufsize)
{
	struct proc_fdinfo* out = (struct proc_fdinfo*) buffer;
	char dirents[4096];
	int* fds = NULL;
	int count = 0, cap = 0, len, i, j, n = 0, maxout = 0;
	long dfd;
	bool is_self;

	if (buffer != NULL)
	{
		// macOS answers a buffer smaller than one entry with ENOMEM
		if (bufsize < (int32_t) sizeof(struct proc_fdinfo))
			return -ENOMEM;
		maxout = bufsize / sizeof(struct proc_fdinfo);
	}

	dfd = _proc_pid_opendir(pid, "fd");
	if (dfd < 0)
		return dfd;

	// Gather the numbers of all open descriptors
	while ((len = LINUX_SYSCALL(__NR_getdents64, dfd, dirents, sizeof(dirents))) > 0)
	{
		int pos = 0;
		while (pos < len)
		{
			struct linux_dirent64* de = (struct linux_dirent64*) &dirents[pos];
			pos += de->d_reclen;
			if (de->d_name[0] < '0' || de->d_name[0] > '9')
				continue;
			if (count == cap)
			{
				int ncap = cap ? cap * 2 : 64;
				int* nfds = (int*) malloc(ncap * sizeof(int));
				if (nfds == NULL)
				{
					free(fds);
					LINUX_SYSCALL(__NR_close, dfd);
					return -ENOMEM;
				}
				if (fds)
					memcpy(nfds, fds, count * sizeof(int));
				free(fds);
				fds = nfds;
				cap = ncap;
			}
			fds[count++] = __simple_atoi(de->d_name, NULL);
		}
	}
	if (len < 0)
	{
		free(fds);
		LINUX_SYSCALL(__NR_close, dfd);
		return errno_linux_to_bsd(len);
	}

	if (buffer == NULL)
	{
		free(fds);
		LINUX_SYSCALL(__NR_close, dfd);
		return (count + PROC_FDLIST_SLACK) * sizeof(struct proc_fdinfo);
	}

	// Ascending order (getdents order is arbitrary); insertion sort is fine
	// for the descriptor counts of a process
	for (i = 1; i < count; i++)
	{
		int v = fds[i];
		for (j = i - 1; j >= 0 && fds[j] > v; j--)
			fds[j + 1] = fds[j];
		fds[j + 1] = v;
	}

	// Our own handle on the directory is not one of the target's descriptors
	is_self = (pid == sys_getpid());

	for (i = 0; i < count && n < maxout; i++)
	{
		char name[16], target[512];
		uint64_t inode;
		int ret, type;

		if (is_self && fds[i] == dfd)
			continue;

		_proc_fdname(name, fds[i]);
		ret = LINUX_SYSCALL(__NR_readlinkat, dfd, name, target, sizeof(target) - 1);
		if (ret < 0)
			continue; // closed in the meantime
		target[ret] = '\0';
		type = _proc_fdtype_from_target(target, &inode);
		if (type == PROC_FDTYPE_OTHER)
			continue;
		out[n].proc_fd = fds[i];
		out[n].proc_fdtype = type;
		n++;
	}

	free(fds);
	LINUX_SYSCALL(__NR_close, dfd);
	return n * sizeof(struct proc_fdinfo);
}

static uint16_t _proc_port_to_net(unsigned int hostport)
{
	// /proc prints ports in host order; macOS keeps them in network order.
	// Darling runs on little-endian hosts only.
	return (uint16_t) (((hostport & 0xff) << 8) | ((hostport >> 8) & 0xff));
}

static const char* _proc_next_token(char** p)
{
	char* start;

	while (**p == ' ' || **p == '\t')
		(*p)++;
	if (**p == '\0')
		return NULL;
	start = *p;
	while (**p != '\0' && **p != ' ' && **p != '\t')
		(*p)++;
	if (**p != '\0')
		*(*p)++ = '\0';
	return start;
}

static uint64_t _proc_parse_hex(const char* s, const char** end, int maxdigits)
{
	uint64_t v = 0;
	int n = 0;

	while (n < maxdigits)
	{
		char c = s[n];
		int d;
		if (c >= '0' && c <= '9')
			d = c - '0';
		else if (c >= 'A' && c <= 'F')
			d = c - 'A' + 10;
		else if (c >= 'a' && c <= 'f')
			d = c - 'a' + 10;
		else
			break;
		v = v * 16 + d;
		n++;
	}
	if (end)
		*end = s + n;
	return v;
}

// Parses "ADDR:PORT" of /proc/net/{tcp,udp}{,6}. Addresses are printed as the
// native words of the in-memory address, so they are stored back unchanged.
// `addr` is the 16-byte address union of struct in_sockinfo.
static bool _proc_parse_inet_endpoint(const char* s, bool v6, void* addr, int* port)
{
	const char* p = s;
	uint32_t* words = (uint32_t*) addr;

	memset(addr, 0, sizeof(struct in6_addr));
	if (v6)
	{
		int i;
		for (i = 0; i < 4; i++)
		{
			const char* e;
			uint32_t w = (uint32_t) _proc_parse_hex(p, &e, 8);
			if (e - p != 8)
				return false;
			words[i] = w;
			p = e;
		}
	}
	else
	{
		const char* e;
		uint32_t w = (uint32_t) _proc_parse_hex(p, &e, 8);
		if (e - p != 8)
			return false;
		words[3] = w; // i46a_addr4 follows three pad words
		p = e;
	}
	if (*p != ':')
		return false;
	*port = _proc_port_to_net((unsigned int) _proc_parse_hex(p + 1, NULL, 4));
	return true;
}

static int _proc_tcp_state_from_linux(unsigned int st)
{
	switch (st)
	{
		case 0x01: return TSI_S_ESTABLISHED;
		case 0x02: return TSI_S_SYN_SENT;
		case 0x03: return TSI_S_SYN_RECEIVED;
		case 0x04: return TSI_S_FIN_WAIT_1;
		case 0x05: return TSI_S_FIN_WAIT_2;
		case 0x06: return TSI_S_TIME_WAIT;
		case 0x07: return TSI_S_CLOSED;
		case 0x08: return TSI_S__CLOSE_WAIT;
		case 0x09: return TSI_S_LAST_ACK;
		case 0x0a: return TSI_S_LISTEN;
		case 0x0b: return TSI_S_CLOSING;
		case 0x0c: return TSI_S_SYN_RECEIVED; // NEW_SYN_RECV
		default: return TSI_S_CLOSED;
	}
}

// Finds the socket with the given inode in the target's
// /proc/<pid>/net/<table> and fills its endpoint. *linux_state is the raw
// state column.
static bool _proc_net_lookup_inet(int32_t pid, const char* table, bool v6,
		uint64_t inode, struct in_sockinfo* ini, unsigned int* linux_state)
{
	char path[64];
	struct rdline_buffer buf;
	const char* line;
	int fd;
	bool found = false;

	__simple_sprintf(path, "/proc/%d/net/%s", pid, table);
	fd = sys_open_nocancel(path, BSD_O_RDONLY, 0);
	if (fd < 0)
		return false;

	_readline_init(&buf);
	while (!found && (line = _readline(fd, &buf)) != NULL)
	{
		// "sl local rem st tx:rx tr:tm retrnsmt uid timeout inode ..."
		char* p = (char*) line;
		const char* tok[10];
		int i;

		for (i = 0; i < 10; i++)
		{
			tok[i] = _proc_next_token(&p);
			if (!tok[i])
				break;
		}
		if (i < 10 || tok[0][0] < '0' || tok[0][0] > '9')
			continue; // header or short line
		if ((uint64_t) __simple_atoi(tok[9], NULL) != inode)
			continue;

		if (!_proc_parse_inet_endpoint(tok[1], v6, &ini->insi_laddr, &ini->insi_lport)
				|| !_proc_parse_inet_endpoint(tok[2], v6, &ini->insi_faddr, &ini->insi_fport))
			continue;
		ini->insi_vflag = v6 ? INI_IPV6 : INI_IPV4;
		*linux_state = (unsigned int) _proc_parse_hex(tok[3], NULL, 2);
		found = true;
	}
	close_internal(fd);
	return found;
}

static bool _proc_net_lookup_unix(int32_t pid, uint64_t inode, struct socket_info* si)
{
	char path[64];
	struct rdline_buffer buf;
	const char* line;
	int fd;
	bool found = false;

	__simple_sprintf(path, "/proc/%d/net/unix", pid);
	fd = sys_open_nocancel(path, BSD_O_RDONLY, 0);
	if (fd < 0)
		return false;

	_readline_init(&buf);
	while (!found && (line = _readline(fd, &buf)) != NULL)
	{
		// "num refcount protocol flags type st inode [path]"
		char* p = (char*) line;
		const char* tok[7];
		const char* upath;
		int i;

		for (i = 0; i < 7; i++)
		{
			tok[i] = _proc_next_token(&p);
			if (!tok[i])
				break;
		}
		if (i < 7 || (uint64_t) __simple_atoi(tok[6], NULL) != inode)
			continue;

		si->soi_family = AF_UNIX;
		si->soi_type = (int) _proc_parse_hex(tok[4], NULL, 4);
		si->soi_protocol = 0;
		si->soi_kind = SOCKINFO_UN;
		if (_proc_parse_hex(tok[3], NULL, 8) & 0x10000) // __SO_ACCEPTCON
			si->soi_options |= SO_ACCEPTCONN;
		if (_proc_parse_hex(tok[5], NULL, 2) == 3) // SS_CONNECTED
			si->soi_state |= SOI_S_ISCONNECTED;

		upath = _proc_next_token(&p);
		if (upath && upath[0] == '/')
		{
			struct vchroot_unexpand_args un;
			strncpy(un.path, upath, sizeof(un.path) - 1);
			un.path[sizeof(un.path) - 1] = '\0';
			if (vchroot_unexpand(&un) != 0)
				strncpy(un.path, upath, sizeof(un.path) - 1);
			si->soi_proto.pri_un.unsi_addr.ua_sun.sun_family = AF_UNIX;
			strncpy(si->soi_proto.pri_un.unsi_addr.ua_sun.sun_path, un.path,
					sizeof(si->soi_proto.pri_un.unsi_addr.ua_sun.sun_path) - 1);
			si->soi_proto.pri_un.unsi_addr.ua_sun.sun_len =
					sizeof(struct sockaddr_un);
		}
		found = true;
	}
	close_internal(fd);
	return found;
}

static long _proc_pidfdinfo_socket(int32_t pid, int fd, void* buffer, int32_t bufsize)
{
	struct socket_fdinfo* info = (struct socket_fdinfo*) buffer;
	static const struct {
		const char* table;
		bool v6;
		int type, protocol;
	} tables[] = {
		{ "tcp", false, SOCK_STREAM, IPPROTO_TCP },
		{ "tcp6", true, SOCK_STREAM, IPPROTO_TCP },
		{ "udp", false, SOCK_DGRAM, IPPROTO_UDP },
		{ "udp6", true, SOCK_DGRAM, IPPROTO_UDP },
	};
	char target[512];
	uint64_t inode;
	long type;
	unsigned int i;

	if (bufsize < (int32_t) sizeof(*info))
		return -ENOMEM;

	type = _proc_fd_lookup(pid, fd, target, sizeof(target), &inode, NULL);
	if (type < 0)
		return type;
	if (type != PROX_FDTYPE_SOCKET)
		return -ENOTSOCK;

	memset(info, 0, sizeof(*info));
	info->pfi.fi_type = PROX_FDTYPE_SOCKET;
	info->pfi.fi_openflags = PROC_FREAD | PROC_FWRITE;
	// Opaque handles: the inode identifies the socket
	info->psi.soi_so = inode;
	info->psi.soi_pcb = inode;
	info->psi.soi_kind = SOCKINFO_GENERIC;

	for (i = 0; i < sizeof(tables) / sizeof(tables[0]); i++)
	{
		struct in_sockinfo* ini;
		unsigned int lst;

		ini = (tables[i].type == SOCK_STREAM)
				? &info->psi.soi_proto.pri_tcp.tcpsi_ini
				: &info->psi.soi_proto.pri_in;
		if (!_proc_net_lookup_inet(pid, tables[i].table, tables[i].v6, inode, ini, &lst))
			continue;

		info->psi.soi_family = tables[i].v6 ? AF_INET6 : AF_INET;
		info->psi.soi_type = tables[i].type;
		info->psi.soi_protocol = tables[i].protocol;
		if (tables[i].type == SOCK_STREAM)
		{
			struct tcp_sockinfo* tcp = &info->psi.soi_proto.pri_tcp;
			info->psi.soi_kind = SOCKINFO_TCP;
			tcp->tcpsi_state = _proc_tcp_state_from_linux(lst);
			tcp->tcpsi_tp = inode;
			if (tcp->tcpsi_state == TSI_S_LISTEN)
				info->psi.soi_options |= SO_ACCEPTCONN;
			else if (tcp->tcpsi_state == TSI_S_ESTABLISHED)
				info->psi.soi_state |= SOI_S_ISCONNECTED;
		}
		else
		{
			info->psi.soi_kind = SOCKINFO_IN;
			if (lst == 0x01) // connected datagram socket
				info->psi.soi_state |= SOI_S_ISCONNECTED;
		}
		return sizeof(*info);
	}

	if (_proc_net_lookup_unix(pid, inode, &info->psi))
		return sizeof(*info);

	// Other families (netlink, packet, ...): the generic record only
	return sizeof(*info);
}

static void _proc_fill_vinfo_stat(struct vinfo_stat* vst, const struct linux_stat* st)
{
	vst->vst_dev = st->st_dev;
	vst->vst_ino = st->st_ino;
	vst->vst_mode = st->st_mode;
	vst->vst_nlink = st->st_nlink;
	vst->vst_uid = st->st_uid;
	vst->vst_gid = st->st_gid;
	vst->vst_size = st->st_size;
	vst->vst_blocks = st->st_blocks;
	vst->vst_blksize = st->st_blksize;
	vst->vst_rdev = st->st_rdev;
}

static long _proc_pidfdinfo_pipe(int32_t pid, int fd, void* buffer, int32_t bufsize)
{
	struct pipe_fdinfo* info = (struct pipe_fdinfo*) buffer;
	char target[512], name[16];
	struct linux_stat st;
	uint64_t inode;
	long type;
	int dfd, access, ret;

	if (bufsize < (int32_t) sizeof(*info))
		return -ENOMEM;

	type = _proc_fd_lookup(pid, fd, target, sizeof(target), &inode, &dfd);
	if (type < 0)
		return type;
	if (type != PROX_FDTYPE_PIPE)
	{
		LINUX_SYSCALL(__NR_close, dfd);
		return -EBADF;
	}

	_proc_fdname(name, fd);
#ifdef __NR_newfstatat
	ret = LINUX_SYSCALL(__NR_newfstatat, dfd, name, &st, 0);
#else
	ret = LINUX_SYSCALL(__NR_fstatat64, dfd, name, &st, 0);
#endif
	LINUX_SYSCALL(__NR_close, dfd);
	if (ret < 0)
		return errno_linux_to_bsd(ret);

	access = _proc_fd_access(pid, fd);

	memset(info, 0, sizeof(*info));
	info->pfi.fi_type = PROX_FDTYPE_PIPE;
	info->pfi.fi_openflags = access;
	_proc_fill_vinfo_stat(&info->pipeinfo.pipe_stat, &st);
	// The two ends of a pipe are told apart by the low bit of their opaque
	// handle; each end names the other as its peer.
	{
		uint64_t self = (inode << 1) | ((access & PROC_FREAD) ? 0 : 1);
		info->pipeinfo.pipe_handle = self;
		info->pipeinfo.pipe_peerhandle = self ^ 1;
	}
	return sizeof(*info);
}

static long _proc_pidfdinfo_kqueue(int32_t pid, int fd, void* buffer, int32_t bufsize)
{
	struct kqueue_fdinfo* info = (struct kqueue_fdinfo*) buffer;
	char target[512], name[16];
	struct linux_stat st;
	uint64_t inode;
	long type;
	int dfd, ret;

	if (bufsize < (int32_t) sizeof(*info))
		return -ENOMEM;

	type = _proc_fd_lookup(pid, fd, target, sizeof(target), &inode, &dfd);
	if (type < 0)
		return type;
	if (type != PROX_FDTYPE_KQUEUE)
	{
		LINUX_SYSCALL(__NR_close, dfd);
		return -EBADF;
	}

	_proc_fdname(name, fd);
#ifdef __NR_newfstatat
	ret = LINUX_SYSCALL(__NR_newfstatat, dfd, name, &st, 0);
#else
	ret = LINUX_SYSCALL(__NR_fstatat64, dfd, name, &st, 0);
#endif
	LINUX_SYSCALL(__NR_close, dfd);
	if (ret < 0)
		return errno_linux_to_bsd(ret);

	memset(info, 0, sizeof(*info));
	info->pfi.fi_type = PROX_FDTYPE_KQUEUE;
	// A kqueue descriptor is always open for reading and writing, is
	// close-on-exec and is not inherited by fork.
	info->pfi.fi_openflags = PROC_FREAD | PROC_FWRITE;
	info->pfi.fi_status = PROC_FP_CLEXEC | PROC_FP_CLFORK;
	// The kqueue is described as an anonymous FIFO-like object. The epoll
	// descriptor behind it has no device or inode number to offer, and the
	// number of queued events is not visible from outside the process.
	info->kqueueinfo.kq_stat.vst_mode = S_IFIFO;
	info->kqueueinfo.kq_stat.vst_blksize = 32;
	info->kqueueinfo.kq_stat.vst_uid = st.st_uid;
	info->kqueueinfo.kq_stat.vst_gid = st.st_gid;
	return sizeof(*info);
}

static long _proc_pidfdinfo(int32_t pid, uint32_t flavor, int fd, void* buffer, int32_t bufsize)
{
	if (!buffer)
		return -EFAULT;

	switch (flavor)
	{
		case PROC_PIDFDVNODEPATHINFO:
			return _proc_pidfdinfo_vnodepath(pid, fd, buffer, bufsize);
		case PROC_PIDFDSOCKETINFO:
			return _proc_pidfdinfo_socket(pid, fd, buffer, bufsize);
		case PROC_PIDFDPIPEINFO:
			return _proc_pidfdinfo_pipe(pid, fd, buffer, bufsize);
		case PROC_PIDFDKQUEUEINFO:
			return _proc_pidfdinfo_kqueue(pid, fd, buffer, bufsize);
		default:
			// Unknown flavors fail with EINVAL, silently: callers may try
			// them very often and stderr is no place for that.
			return -EINVAL;
	}
}

static long _proc_pidinfo_pathinfo(int32_t pid, void* buffer, int32_t bufsize)
{
	struct vchroot_unexpand_args args;
	uint64_t fullLength;

	// the sizes the kernel takes; a negative one counts as a large one
	if ((uint32_t)bufsize < PROC_PIDPATHINFO_SIZE)
		return -ENOMEM;
	if ((uint32_t)bufsize > PROC_PIDPATHINFO_MAXSIZE)
		return -EOVERFLOW;

	int rv = dserver_rpc_get_executable_path(pid, args.path, sizeof(args.path), &fullLength);

	if (rv < 0) 
	{
		__simple_fprintf(2, "dserver_rpc_get_executable_path failed internally: %d\n", rv);
		__simple_abort();
	}
	else if (rv > 0) 
	{
		return -rv;
	}

	rv = vchroot_unexpand(&args);
	if (rv != 0)
		return rv;

	if (strlen(args.path) >= (size_t)bufsize)
		return -ENOSPC;
	if (buffer == NULL)
		return -EFAULT;

	// strncpy() clears the rest of the buffer, which the kernel does too.
	// The call returns 0, not a length: proc_pidpath() measures the string.
	strncpy(buffer, args.path, bufsize);
	return 0;
}

static long _proc_pidinfo_taskinfo(int32_t pid, void* buffer, int32_t bufsize)
{
	if (!buffer)
		return -EFAULT;
	if (bufsize < sizeof(struct proc_taskinfo))
		return -ENOMEM;

	char path[64], stat[1024];
	char *statptr;
	const char* elem;

	memset(buffer, 0, bufsize);
	struct proc_taskinfo* ti = (struct proc_taskinfo*) buffer;

	__simple_sprintf(path, "/proc/%d/stat", pid);
	if (!read_string(path, stat, sizeof(stat)))
		return -ESRCH;

#define READELEM() elem = next_stat_elem(&statptr); if (!elem) goto reterr

	statptr = stat;
	skip_stat_elems(&statptr, 9); // skip until minflt
	READELEM();
	int32_t minflt = __simple_atoi(elem, NULL);

	skip_stat_elems(&statptr, 1); // skip until majflt
	READELEM();
	int32_t majflt = __simple_atoi(elem, NULL);

	skip_stat_elems(&statptr, 1); // skip until utime
	READELEM();
	uint64_t utime = __simple_atoi(elem, NULL);

	READELEM();
	uint64_t stime = __simple_atoi(elem, NULL);

	skip_stat_elems(&statptr, 2); // skip until priority
	READELEM();
	// Can be negative, according to docs.
	int32_t priority = (elem[0] == '-') ? -__simple_atoi(elem + 1, NULL) : __simple_atoi(elem, NULL);

	skip_stat_elems(&statptr, 1); // skip until num_threads
	READELEM();
	int32_t num_threads = __simple_atoi(elem, NULL);

	skip_stat_elems(&statptr, 2); // skip until vsize
	READELEM();
	uint64_t vsize = __simple_atoi(elem, NULL);

	READELEM();
	uint64_t rss = __simple_atoi(elem, NULL);

	ti->pti_virtual_size = vsize;
	long page_size = native_sysconf(LINUX_SC_PAGESIZE);
	if (page_size <= 0)
		page_size = 4096;
	ti->pti_resident_size = rss * page_size;
	// in mach absolute time units, like proc_pid_rusage()
	long ticks_per_sec = native_sysconf(LINUX_SC_CLK_TCK);
	if (ticks_per_sec <= 0)
		ticks_per_sec = 100;
	ti->pti_total_user = darling_ns_to_mach((utime * 1000000000ULL) / ticks_per_sec);
	ti->pti_total_system = darling_ns_to_mach((stime * 1000000000ULL) / ticks_per_sec);
	// ti->pti_threads_user
	// ti->pti_threads_system
	// ti->pti_policy
	ti->pti_faults = minflt + majflt;
	// ti->pti_pageins
	// ti->pti_cow_faults
	// ti->pti_messages_sent
	// ti->pti_messages_received
	// ti->pti_syscalls_mach
	// ti->pti_syscalls_unix
	// ti->pti_csw
	ti->pti_threadnum = num_threads;
	// ti->pti_numrunning
	ti->pti_priority = priority;

	return sizeof(struct proc_taskinfo);
reterr:
	return -EINVAL;
}

static long _proc_pidinfo_taskallinfo(int32_t pid, void* buffer, int32_t bufsize)
{
	if (!buffer)
		return -EFAULT;
	if (bufsize < sizeof(struct proc_taskallinfo))
		return -ENOMEM;
	
	long err = _proc_pidinfo_tbsdinfo(pid, buffer + offsetof(struct proc_taskallinfo, pbsd), sizeof(struct proc_bsdinfo));
	
	if (err < 0)
		return err;

	err = _proc_pidinfo_taskinfo(pid, buffer + offsetof(struct proc_taskallinfo, ptinfo), sizeof(struct proc_taskinfo));

	if (err < 0)
		return err;
	
	return sizeof(struct proc_taskallinfo);
}

// The list holds thread handles (what pthread_self() is made of), which PROC_PIDTHREADINFO
// takes; only the server knows them.
static long _proc_pidinfo_listthreads(int32_t pid, void* buffer, int32_t bufsize)
{
	uint64_t count = 0;
	int ret;

	if (!buffer)
		return -EFAULT;
	if (bufsize < 0)
		return -EINVAL;

	ret = dserver_rpc_proc_list_threads(pid, (uint64_t*) buffer, bufsize / sizeof(uint64_t), &count);
	if (ret < 0)
		return errno_linux_to_bsd(ret);

	return count * sizeof(uint64_t);
}

long sys_proc_info_extended_id(uint32_t callnum, int32_t pid, uint32_t flavor,
		uint32_t flags, uint64_t ext_id, uint64_t arg, void* buffer, int32_t bufsize)
{
	// proc_pidpath_audittoken() asks for the pid of one pid version only.
	// PIF_COMPARE_UNIQUEID is not implemented.
	if (flags & PIF_COMPARE_IDVERSION)
	{
		long ret = _check_pid_version(pid, (uint32_t) ext_id);
		if (ret != 0)
			return ret;
	}
	return sys_proc_info(callnum, pid, flavor, arg, buffer, bufsize);
}

// The mach_absolute_time() at which a process started, from its start time in
// /proc/<pid>/stat (ticks since boot, on the boot-time clock). The time since
// the start is measured on that clock and taken off the monotonic clock that
// mach_absolute_time() counts, so the two clocks need not agree.
static uint64_t start_abstime(uint64_t starttime, long ticks_per_sec)
{
	struct { long tv_sec; long tv_nsec; } boot;
	uint64_t now = darling_monotonic_ns();
	uint64_t since_boot, started, running;

	if (LINUX_SYSCALL(__NR_clock_gettime, LINUX_CLOCK_BOOTTIME, &boot) != 0)
		return 0;

	since_boot = (uint64_t) boot.tv_sec * 1000000000ULL + boot.tv_nsec;
	started = starttime / ticks_per_sec * 1000000000ULL
		+ (starttime % ticks_per_sec) * 1000000000ULL / ticks_per_sec;
	running = since_boot > started ? since_boot - started : 0;

	return darling_ns_to_mach(now > running ? now - running : 0);
}

static long _proc_pidinfo_pidrusage(int32_t pid, uint32_t flavor, void* buffer, int32_t bufsize)
{
	if (!buffer)
		return -EFAULT;

	size_t size;
	switch (flavor)
	{
		case RUSAGE_INFO_V0:
			size = sizeof(struct rusage_info_v0);
			break;
		case RUSAGE_INFO_V1:
			size = sizeof(struct rusage_info_v1);
			break;
		case RUSAGE_INFO_V2:
			size = sizeof(struct rusage_info_v2);
			break;
		case RUSAGE_INFO_V3:
			size = sizeof(struct rusage_info_v3);
			break;
		case RUSAGE_INFO_V4:
			size = sizeof(struct rusage_info_v4);
			break;
		case RUSAGE_INFO_V5:
			size = sizeof(struct rusage_info_v5);
			break;
#ifdef RUSAGE_INFO_V6
		case RUSAGE_INFO_V6:
			size = sizeof(struct rusage_info_v6);
			break;
#endif
		default:
			return -EINVAL;
	}

	if (bufsize > 0 && (size_t)bufsize < size)
		return -ENOSPC;

	memset(buffer, 0, size);
	struct rusage_info_v0* ri = (struct rusage_info_v0*) buffer;

	char path[64], stat[1024];
	char *statptr;
	const char* elem;

	if (pid <= 0)
		pid = sys_getpid();

	__simple_sprintf(path, "/proc/%d/stat", pid);
	if (!read_string(path, stat, sizeof(stat)))
		return -ESRCH;

	statptr = stat;
	skip_stat_elems(&statptr, 9); // skip until minflt
	elem = next_stat_elem(&statptr);
	if (!elem) return -EINVAL;

	skip_stat_elems(&statptr, 1); // skip until majflt
	elem = next_stat_elem(&statptr);
	if (!elem) return -EINVAL;
	uint64_t majflt = __simple_atoi(elem, NULL);

	skip_stat_elems(&statptr, 1); // skip until utime
	elem = next_stat_elem(&statptr);
	if (!elem) return -EINVAL;
	uint64_t utime = __simple_atoi(elem, NULL);

	elem = next_stat_elem(&statptr); // stime
	if (!elem) return -EINVAL;
	uint64_t stime = __simple_atoi(elem, NULL);

	// cutime, cstime, priority, nice, num_threads, itrealvalue
	skip_stat_elems(&statptr, 6);
	elem = next_stat_elem(&statptr); // starttime, in ticks since boot
	if (!elem) return -EINVAL;
	uint64_t starttime = __simple_atoi(elem, NULL);
	elem = next_stat_elem(&statptr); // vsize
	elem = next_stat_elem(&statptr); // rss, in pages
	if (!elem) return -EINVAL;
	uint64_t rss = __simple_atoi(elem, NULL);

	long ticks_per_sec = native_sysconf(LINUX_SC_CLK_TCK);
	if (ticks_per_sec <= 0)
		ticks_per_sec = 100;
	long page_size = native_sysconf(LINUX_SC_PAGESIZE);
	if (page_size <= 0)
		page_size = 4096;

	// in mach absolute time units, like on Apple silicon: callers convert with mach_timebase_info
	ri->ri_user_time = darling_ns_to_mach((utime * 1000000000ULL) / ticks_per_sec);
	ri->ri_system_time = darling_ns_to_mach((stime * 1000000000ULL) / ticks_per_sec);
	ri->ri_proc_start_abstime = start_abstime(starttime, ticks_per_sec);
	ri->ri_pageins = majflt;
	ri->ri_resident_size = rss * page_size;
	ri->ri_phys_footprint = rss * page_size;

	if (flavor < RUSAGE_INFO_V2)
		return 0;

	// Linux shows these only for processes that the caller may trace. They stay 0 for others.
	// It counts a write when the page becomes dirty, macOS when it goes to the disk.
	__simple_sprintf(path, "/proc/%d/io", pid);
	if (read_string(path, stat, sizeof(stat)))
	{
		struct rusage_info_v2* ri2 = (struct rusage_info_v2*) buffer;
		const char* bytes = strstr(stat, "\nread_bytes: ");
		if (bytes)
			ri2->ri_diskio_bytesread = __simple_atoi(bytes + 13, NULL);
		bytes = strstr(stat, "\nwrite_bytes: ");
		if (bytes)
			ri2->ri_diskio_byteswritten = __simple_atoi(bytes + 14, NULL);
	}

	return 0;
}

static long _proc_pidinfo_vnodepathinfo(int32_t pid, void* buffer, int32_t bufsize)
{
	if (!buffer)
		return -EFAULT;
	if (bufsize < sizeof(struct proc_vnodepathinfo))
		return -ENOSPC;

	struct proc_vnodepathinfo* info = (struct proc_vnodepathinfo*) buffer;
	memset(info, 0, sizeof(*info));

	if (pid <= 0)
		pid = sys_getpid();

	char linkpath[64];
	char target[4096];
	int ret;

	// 1. CWD
	__simple_sprintf(linkpath, "/proc/%d/cwd", pid);
	ret = sys_readlink(linkpath, target, sizeof(target) - 1);
	if (ret > 0)
	{
		target[ret] = '\0';
		struct vchroot_unexpand_args unex;
		strncpy(unex.path, target, sizeof(unex.path) - 1);
		unex.path[sizeof(unex.path) - 1] = '\0';
		if (vchroot_unexpand(&unex) == 0)
			strncpy(info->pvi_cdir.vip_path, unex.path, sizeof(info->pvi_cdir.vip_path) - 1);
		else
			strncpy(info->pvi_cdir.vip_path, target, sizeof(info->pvi_cdir.vip_path) - 1);
	}
	else
	{
		strcpy(info->pvi_cdir.vip_path, "/");
	}

	info->pvi_cdir.vip_vi.vi_type = 2; // VDIR
	darling_stat64_t st_cwd;
	if (sys_stat64(info->pvi_cdir.vip_path, &st_cwd) == 0)
	{
		info->pvi_cdir.vip_vi.vi_stat.vst_dev = st_cwd.st_dev;
		info->pvi_cdir.vip_vi.vi_stat.vst_mode = st_cwd.st_mode;
		info->pvi_cdir.vip_vi.vi_stat.vst_ino = st_cwd.st_ino;
		info->pvi_cdir.vip_vi.vi_stat.vst_uid = st_cwd.st_uid;
		info->pvi_cdir.vip_vi.vi_stat.vst_gid = st_cwd.st_gid;
		info->pvi_cdir.vip_vi.vi_stat.vst_size = st_cwd.st_size;
	}

	// 2. ROOT
	__simple_sprintf(linkpath, "/proc/%d/root", pid);
	ret = sys_readlink(linkpath, target, sizeof(target) - 1);
	if (ret > 0)
	{
		target[ret] = '\0';
		struct vchroot_unexpand_args unex;
		strncpy(unex.path, target, sizeof(unex.path) - 1);
		unex.path[sizeof(unex.path) - 1] = '\0';
		if (vchroot_unexpand(&unex) == 0)
			strncpy(info->pvi_rdir.vip_path, unex.path, sizeof(info->pvi_rdir.vip_path) - 1);
		else
			strncpy(info->pvi_rdir.vip_path, target, sizeof(info->pvi_rdir.vip_path) - 1);
	}
	else
	{
		strcpy(info->pvi_rdir.vip_path, "/");
	}

	info->pvi_rdir.vip_vi.vi_type = 2; // VDIR
	darling_stat64_t st_root;
	if (sys_stat64(info->pvi_rdir.vip_path, &st_root) == 0)
	{
		info->pvi_rdir.vip_vi.vi_stat.vst_dev = st_root.st_dev;
		info->pvi_rdir.vip_vi.vi_stat.vst_mode = st_root.st_mode;
		info->pvi_rdir.vip_vi.vi_stat.vst_ino = st_root.st_ino;
		info->pvi_rdir.vip_vi.vi_stat.vst_uid = st_root.st_uid;
		info->pvi_rdir.vip_vi.vi_stat.vst_gid = st_root.st_gid;
		info->pvi_rdir.vip_vi.vi_stat.vst_size = st_root.st_size;
	}

	return sizeof(struct proc_vnodepathinfo);
}
