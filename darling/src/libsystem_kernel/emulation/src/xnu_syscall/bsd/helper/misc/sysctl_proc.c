#include <darling/emulation/xnu_syscall/bsd/helper/misc/sysctl_proc.h>

#include <sys/sysctl.h>
#include <sys/errno.h>
#include <stdbool.h>

#include <darling/emulation/xnu_syscall/bsd/impl/dirent/getdirentries.h>
#include <darling/emulation/xnu_syscall/bsd/impl/unistd/close.h>
#include <darling/emulation/xnu_syscall/bsd/impl/unistd/read.h>
#include <darling/emulation/xnu_syscall/bsd/impl/unistd/getuid.h>
#include <darling/emulation/xnu_syscall/bsd/impl/unistd/getgid.h>
#include <darling/emulation/xnu_syscall/bsd/impl/fcntl/open.h>
#include <darling/emulation/common/simple.h>
#include <darling/emulation/conversion/dirent/getdirentries.h>
#include <darling/emulation/conversion/fcntl/open.h>
#include <darling/emulation/conversion/stat/dev.h>
#include <darling/emulation/xnu_syscall/bsd/helper/misc/readline.h>
#include <darling/emulation/linux_premigration/elfcalls_wrapper.h>
#include <darling/emulation/xnu_syscall/bsd/helper/misc/host_platform.h>

#include <darlingserver/rpc.h>

#ifndef isdigit
#	define isdigit(c) (c >= '0' && c <= '9')
#endif
#ifndef DT_DIR
#	define DT_DIR	4
#endif

struct kinfo_proc_chain
{
	struct kinfo_proc_chain* next;
	struct kinfo_proc kinfo;
};

static struct kinfo_proc_chain* load_proc(const char* name, int what, int flag);
static void free_chain(struct kinfo_proc_chain* chain);

extern void free(void* ptr);
extern void* malloc(__SIZE_TYPE__ len);
extern __SIZE_TYPE__ strlen(const char* ptr);
extern char* strcpy(char* dst, const char* src);
extern void* memset(void*, int, __SIZE_TYPE__);
extern void* memcpy(void* dest, const void*, __SIZE_TYPE__);
extern int strncmp(const char* str1, const char* str2, __SIZE_TYPE__ num);

// glibc bits/confname.h
#define _SC_CLK_TCK 2
extern char *strncpy(char *dest, const char *src, __SIZE_TYPE__ n);
extern char *strrchr(const char *str, int ch);

// Like on macOS, the kernel (kernel_task, pid 0) is among the processes the kern.proc sysctls list.
// It is owned by root and is its own parent and process group. The server that stands for it
// is not a process of the guest, so there is nothing in /proc to read it from.
static bool proc_is_zombie(const char* name);
static bool kernel_proc_matches(int what, int flag)
{
	switch (what)
	{
		case KERN_PROC_ALL:
		case KERN_PROC_LCID:
			return true;
		case KERN_PROC_PID:
		case KERN_PROC_PGRP:
		case KERN_PROC_UID:
		case KERN_PROC_RUID:
			return flag == 0;
		default:
			return false;
	}
}

static struct kinfo_proc_chain* load_kernel_proc(void)
{
	struct kinfo_proc_chain* kinfo = (struct kinfo_proc_chain*) malloc(sizeof(*kinfo));
	if (kinfo == NULL)
		return NULL;
	memset(kinfo, 0, sizeof(*kinfo));

	strcpy(kinfo->kinfo.kp_proc.p_comm, "kernel_task");
	kinfo->kinfo.kp_proc.p_pid = 0;
	kinfo->kinfo.kp_proc.p_stat = SRUN;
#if defined(__LP64__)
	kinfo->kinfo.kp_proc.p_flag |= P_LP64;
#endif
	return kinfo;
}

int _sysctl_proc(int what, int flag, struct kinfo_proc* out, unsigned long* buflen)
{
	int fd, ret = 0;
	// Must be at least as large as the longest directory record, so that
	// sys_getdirentries never has to drop an entry that does not fit.
	char dents[1024];
	long basep = 0;
	int nproc = 0;
	struct kinfo_proc_chain *first = NULL, *last = NULL;

	if (buflen == NULL)
		return -EFAULT;

	if (kernel_proc_matches(what, flag))
	{
		// Avoid loading process info unless really needed
		if (what != KERN_PROC_ALL || *buflen > 0)
		{
			first = last = load_kernel_proc();
			if (first != NULL)
				nproc++;
		}
		else
			nproc++;
	}

	// KERN_PROC_PID names one process, so only its /proc entry is read. Listing every process and keeping the one
	// asked for cost darlingserver calls and file reads for every process (milliseconds per query), and debugger
	// checks (P_TRACED of the caller itself) make this query often.
	if (what == KERN_PROC_PID)
	{
		if (flag > 0)
		{
			char name[16];
			__simple_sprintf(name, "%d", flag);
			struct kinfo_proc_chain* cur = load_proc(name, what, flag);
			if (cur != NULL)
			{
				nproc++;
				cur->next = NULL;
				if (last != NULL)
					last->next = cur;
				else
					first = cur;
				last = cur;
			}
		}
		fd = -1;
		goto done;
	}

	fd = sys_open_nocancel("/proc", BSD_O_RDONLY | BSD_O_DIRECTORY, 0);
	if (fd >= 0)
	{
		ret = sys_getdirentries(fd, (char*) dents, sizeof(dents), &basep);
		if (ret <= 0 && host_platform_is_android())
		{
			// QUIRK: on Android the guest's /proc can be empty or unreadable
			// while the host's procfs, mounted at /Volumes/SystemRoot/proc,
			// lists the processes, so the process list is read from there.
			// Evidence: contributor observation on Android (tier 2, not
			// reproduced by us). Not active on other hosts, where an empty
			// /proc is a legitimate answer and the host's processes must not
			// leak into the guest's list. Test: none off Android.
			close_internal(fd);
			fd = -1;
		}
	}

	if (fd < 0 && host_platform_is_android())
	{
		fd = sys_open_nocancel("/Volumes/SystemRoot/proc", BSD_O_RDONLY | BSD_O_DIRECTORY, 0);
		if (fd >= 0)
		{
			basep = 0;
			ret = sys_getdirentries(fd, (char*) dents, sizeof(dents), &basep);
		}
	}
	if (fd < 0)
	{
		free_chain(first);
		return fd;
	}

	while (ret > 0)
	{
		int pos = 0;
		
		while (pos < ret)
		{
			struct bsd_dirent* dent = (struct bsd_dirent*) &dents[pos];
			struct kinfo_proc_chain* cur;
			// __simple_printf("Looking at %s\n", dent->d_name);

			if (dent->d_type != DT_DIR || !isdigit(dent->d_name[0]))
			{
				pos += dent->d_reclen;
				continue;
			}

			// Avoid loading process info unless really needed
			if (what != KERN_PROC_ALL || *buflen > 0)
			{
				// load_proc asks darlingserver whether the pid is one of its processes
				cur = load_proc(dent->d_name, what, flag);

				if (cur != NULL)
				{
					nproc++;

					if (first == NULL)
						first = cur;
					if (last != NULL)
						last->next = cur;
					cur->next = NULL;
					last = cur;
				}
			}
			else
			{
				bool is_64_bit;
				if (dserver_rpc_task_is_64_bit(__simple_atoi(dent->d_name, NULL), &is_64_bit) >= 0 || proc_is_zombie(dent->d_name))
					nproc++;
			}

			pos += dent->d_reclen;
		}
		ret = sys_getdirentries(fd, (char*) dents, sizeof(dents), &basep);
	}

done:
	if (out == NULL)
	{
		// XNU's size probe has KERN_PROCSLOP (5 * sizeof(struct kinfo_proc)) of headroom for every KERN_PROC query,
		// so a process created between a caller's size probe and its fetch does not make the fetch fail.
		// Evidence: black-box observation on macOS 26.7.3 and 10.14.4 (a probe for one process is 6 structures).
		// Test: darling/tests/sysctl-kern-proc-slop.c
		const unsigned long slop = 5;
		*buflen = (unsigned long)(nproc + slop) * sizeof(struct kinfo_proc);
		ret = 0;
	}
	else if (*buflen < nproc*sizeof(struct kinfo_proc))
	{
		*buflen = nproc*sizeof(struct kinfo_proc);
		ret = -ENOMEM;
	}
	else
	{
		struct kinfo_proc_chain *next;
		int i;

		*buflen = nproc*sizeof(struct kinfo_proc);

		next = first;
		for (i = 0; next != NULL && out != NULL; i++)
		{
			memcpy(&out[i], &next->kinfo, sizeof(struct kinfo_proc));
			next = next->next;
		}
	}

	free_chain(first);
	if (fd >= 0)
		close_internal(fd);

	// __simple_printf("sysctl_proc returning %d, len %d\n", ret, *buflen);
	return ret;
}

static const char* path_basename(const char* path)
{
	const char* base = path;
	for (const char* p = path; *p != '\0'; ++p) {
		if (*p == '/')
			base = p + 1;
	}
	return base;
}

bool darling_process_name(int pid, char* out, unsigned long size)
{
	char path[1024];
	uint64_t fullLength = 0;
	const char* base = "";

	if (size == 0)
		return false;
	// The Mach-O executable darlingserver recorded for the process (inherited by forked children)...
	if (dserver_rpc_get_executable_path(pid, path, sizeof(path), &fullLength) != 0)
		return false; // darlingserver does not know it: host process or already gone
	path[sizeof(path) - 1] = '\0';
	base = path_basename(path);
	// ...or, when a registered guest has none yet, argv[0] from its command line.
	if (*base == '\0') {
		char cmdpath[48];
		__simple_sprintf(cmdpath, "/proc/%d/cmdline", pid);
		if (!read_string(cmdpath, path, sizeof(path)))
			return false;
		path[sizeof(path) - 1] = '\0';
		base = path_basename(path);
	}
	// The loader's own name is not a Mach-O process name: keep the caller's fallback.
	if (*base == '\0' || (base[0] == 'm' && base[1] == 'l' && base[2] == 'd' && base[3] == 'r' && base[4] == '\0'))
		return false;

	unsigned long i = 0;
	for (; i + 1 < size && base[i] != '\0'; ++i)
		out[i] = base[i];
	out[i] = '\0';
	return true;
}

bool read_string(const char* path, char* dst, int maxlen)
{
	int fd, rd;

	fd = sys_open_nocancel(path, BSD_O_RDONLY, 0);
	if (fd < 0)
		return false;

	rd = sys_read_nocancel(fd, dst, maxlen-1);
	if (rd >= 0)
		dst[rd] = '\0';

	close_internal(fd);
	return rd >= 0;
}

const char* next_stat_elem(char** buf)
{
	char* start;

	if (!buf || !*buf)
		return NULL;

	start = *buf;

	if (!*start)
		return NULL;
	else if (*start == '(')
	{
		char* end;

		start++;
		end = strrchr(start, ')');
		if (!end)
		{
			*buf = start + strlen(start);
			return NULL;
		}

		*end = '\0';
		end++;
		if (*end != '\0' && *end == ' ')
			end++;
		*buf = end;
		return start;
	}
	else
	{
		char* end;

		end = start;
		while (*end != ' ' && *end != '\0')
			end++;

		if (*end == ' ')
		{
			*end = '\0';
			*buf = end + 1;
		}
		else
		{
			*buf = end;
		}
		return start;
	}
}

void skip_stat_elems(char** buf, int count)
{
	int i;
	for (i = 0; i < count; i++)
		next_stat_elem(buf);
}

void darling_process_uidgid(int pid, int* uid, int* gid)
{
	int32_t target_uid = 0, target_gid = 0;

	// Read-only: the credentials the target's audit token carries. Ids are unsigned, so a
	// negative value is a real id (nobody is -2): only the reply code says whether they are valid.
	// An unknown or dead target falls back to our own credentials.
	if (dserver_rpc_process_uidgid(pid, &target_uid, &target_gid) == 0)
	{
		*uid = target_uid;
		*gid = target_gid;
		return;
	}

	*uid = sys_getuid();
	*gid = sys_getgid();
}

bool proc_start_time(uint64_t starttime, uint64_t* sec, uint64_t* usec)
{
	// The host's boot time does not change: /proc/stat is read once per process, not once per process listed
	static uint64_t btime, ticks_per_sec;

	if (__atomic_load_n(&btime, __ATOMIC_ACQUIRE) == 0)
	{
		struct rdline_buffer rbuf;
		int statfd = sys_open_nocancel("/proc/stat", BSD_O_RDONLY, 0);

		if (statfd < 0)
			return false;

		_readline_init(&rbuf);

		uint64_t found = 0;
		const char* line = NULL;

		while ((line = _readline(statfd, &rbuf)) != NULL)
		{
			if (strncmp(line, "btime ", 6) == 0)
			{
				found = __simple_atoi(line + 6, NULL);
				break;
			}
		}

		close_internal(statfd);

		// if we see `line == NULL`, we didn't break out early, so we didn't see "btime"
		if (line == NULL)
			return false;

		ticks_per_sec = native_sysconf(_SC_CLK_TCK);
		__atomic_store_n(&btime, found, __ATOMIC_RELEASE);
	}

	*sec = btime + starttime / ticks_per_sec;
	*usec = (starttime % ticks_per_sec) * 1000000 / ticks_per_sec;
	return true;
}

static bool proc_is_zombie(const char* name)
{
	char path[56];
	char stat[1024];
	__simple_sprintf(path, "/proc/%s/stat", name);
	if (!read_string(path, stat, sizeof(stat)))
		return false;
	// (pid, the name in parentheses, which may hold parentheses and spaces of its own, then the state)
	const char* end = strrchr(stat, ')');
	return end != NULL && end[1] == ' ' && end[2] == 'Z';
}

static struct kinfo_proc_chain* load_proc(const char* name, int what, int flag)
{
	char path[56];
	char stat[1024];
	char *statptr;
	const char* elem;
	struct kinfo_proc_chain* kinfo;
	int uid, gid;

	__simple_sprintf(path, "/proc/%s/stat", name);

	kinfo = (struct kinfo_proc_chain*) malloc(sizeof(*kinfo));
	memset(kinfo, 0, sizeof(*kinfo));

	kinfo->kinfo.kp_proc.p_pid = __simple_atoi(name, NULL);

	bool is_64_bit;
	if (dserver_rpc_task_is_64_bit(kinfo->kinfo.kp_proc.p_pid, &is_64_bit) < 0) {
		if (!proc_is_zombie(name))
			goto retnull;
		is_64_bit = true;
	}
	if (is_64_bit)
		kinfo->kinfo.kp_proc.p_flag |= P_LP64;

	if (!read_string(path, stat, sizeof(stat)))
		goto retnull;

	statptr = stat;
	skip_stat_elems(&statptr, 1); // skip pid

#define READELEM() elem = next_stat_elem(&statptr); if (!elem) goto retnull

	// comm
	READELEM();
	if (!darling_process_name(kinfo->kinfo.kp_proc.p_pid, kinfo->kinfo.kp_proc.p_comm, sizeof(kinfo->kinfo.kp_proc.p_comm)))
	{
		strncpy(kinfo->kinfo.kp_proc.p_comm, elem, sizeof(kinfo->kinfo.kp_proc.p_comm) - 1);
		kinfo->kinfo.kp_proc.p_comm[sizeof(kinfo->kinfo.kp_proc.p_comm) - 1] = '\0';
	}

	// process state
	READELEM();
	switch (*elem)
	{
		case 'R':
			kinfo->kinfo.kp_proc.p_stat = SRUN;
			break;
		case 'S':
		case 'D':
			kinfo->kinfo.kp_proc.p_stat = SSLEEP;
			break;
		case 'T':
			kinfo->kinfo.kp_proc.p_stat = SSTOP;
			break;
		case 'Z':
			kinfo->kinfo.kp_proc.p_stat = SZOMB;
			break;
		default:
			kinfo->kinfo.kp_proc.p_stat = SSLEEP;
	}

	// ppid
	READELEM();
	kinfo->kinfo.kp_eproc.e_ppid = __simple_atoi(elem, NULL);

	// pgid
	READELEM();
	kinfo->kinfo.kp_eproc.e_pgid = __simple_atoi(elem, NULL);

	// sid
	READELEM();
	if (what == KERN_PROC_SESSION)
	{
		int sid = __simple_atoi(elem, NULL);
		if (sid != flag)
			goto retnull;
	}

	// tty_nr
	READELEM();
	kinfo->kinfo.kp_eproc.e_tdev = dev_linux_to_bsd((unsigned int)__simple_atoi(elem, NULL));
	if (kinfo->kinfo.kp_eproc.e_tdev != 0)
		kinfo->kinfo.kp_proc.p_flag |= P_CONTROLT;

	skip_stat_elems(&statptr, 10);

	READELEM();
	kinfo->kinfo.kp_proc.p_priority = __simple_atoi(elem, NULL);

	READELEM();
	kinfo->kinfo.kp_proc.p_nice = elem[0] == '-' ? -__simple_atoi(elem + 1, NULL) : __simple_atoi(elem, NULL);

	skip_stat_elems(&statptr, 2);

	READELEM();
	uint64_t start_sec, start_usec;
	if (proc_start_time(__simple_atoi(elem, NULL), &start_sec, &start_usec))
	{
		kinfo->kinfo.kp_proc.p_starttime.tv_sec = start_sec;
		kinfo->kinfo.kp_proc.p_starttime.tv_usec = start_usec;
	}

	// The process's own guest credentials, not always the container's.
	darling_process_uidgid(__simple_atoi(name, NULL), &uid, &gid);

	kinfo->kinfo.kp_eproc.e_pcred.p_ruid = uid;
	kinfo->kinfo.kp_eproc.e_pcred.p_svuid = uid;
	kinfo->kinfo.kp_eproc.e_pcred.p_rgid = gid;
	kinfo->kinfo.kp_eproc.e_pcred.p_svgid = gid;
	kinfo->kinfo.kp_eproc.e_ucred.cr_uid = uid;

	switch (what)
	{
		case KERN_PROC_ALL:
			break;
		case KERN_PROC_PID:
			if (flag != kinfo->kinfo.kp_proc.p_pid)
				goto retnull;
			break;
		case KERN_PROC_TTY:
			if (flag != kinfo->kinfo.kp_eproc.e_tdev)
				goto retnull;
			break;
		case KERN_PROC_UID:
			if (flag != kinfo->kinfo.kp_eproc.e_ucred.cr_uid)
				goto retnull;
			break;
		case KERN_PROC_PGRP:
			if (flag != kinfo->kinfo.kp_eproc.e_pgid)
				goto retnull;
			break;
		case KERN_PROC_SESSION:
			// Not present in the struct
			// Apple plans to introduce ki_sid?
			// -> Evaluated above
			break;
		case KERN_PROC_RUID:
			if (flag != kinfo->kinfo.kp_eproc.e_pcred.p_ruid)
				goto retnull;
			break;
		case KERN_PROC_LCID:
			break;
		default:
			goto retnull;
	}

	return kinfo;
retnull:
	free(kinfo);
	return NULL;
}

static void free_chain(struct kinfo_proc_chain* chain)
{
	struct kinfo_proc_chain* next = chain;

	while (chain != NULL)
	{
		next = chain->next;
		free(chain);
		chain = next;
	}
}

int _sysctl_procargs(int pid, char* buf, unsigned long* buflen)
{
	bool is_64_bit;
	if (dserver_rpc_task_is_64_bit(pid, &is_64_bit) < 0)
		return -ESRCH;

	char path[56];
	char cmdline[2048];
	int argc = 0, i, arg0len = 0, argslen = 0;
	int totallen, ret = 0;

	__simple_sprintf(path, "/proc/%d/cmdline", pid);

	if (!read_string(path, cmdline, sizeof(cmdline)))
		return -ENOTDIR;

	if (!cmdline[0])
	{
		int len;

		// Provide comm instead
		__simple_sprintf(path, "/proc/%d/comm", pid);
		
		if (!read_string(path, cmdline, sizeof(cmdline)))
			return -ENOTDIR;

		len = strlen(cmdline);
		cmdline[len-1] = '\0'; // comm ends with \r
	}

	for (i = 0; i < sizeof(cmdline)-1; i++)
	{
		if (!cmdline[i])
		{
			argc++;
			if (argc == 1)
				arg0len = i;
		}
		if (i > 0 && !cmdline[i-1] && !cmdline[i])
		{
			argslen = i;
			break;
		}
	}
	totallen = sizeof(int) + arg0len + 2 + argslen + 1;

	if (*buflen < totallen)
	{
		*buflen = totallen;
		ret = (buf) ? -ENOSPC : 0;
	}
	else
	{
		*buflen = totallen;
		memcpy(buf, &argc, sizeof(argc));
		strcpy(buf+sizeof(argc), cmdline); // copy arg0 as executable_path (TODO: not 100% correct)
		buf[sizeof(argc)+arg0len+1] = 0;
		buf[sizeof(argc)+arg0len+2] = 0;
		memcpy(buf+sizeof(argc)+arg0len+2, cmdline, argslen+1);
	}

	return ret;
}
