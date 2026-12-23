#include <darling/emulation/xnu_syscall/bsd/impl/process/posix_spawn.h>

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/spawn.h>
#include <darlingserver/launch-requirement.h>
#include <mach/mach_param.h>
#include <mach/task_special_ports.h>
#include <sys/fcntl.h>
#include <sys/errno.h>
#include <sys/resource.h>
#include <sys/signal.h>
#include <_libkernel_init.h>

#include <darling/emulation/xnu_syscall/bsd/impl/process/execve.h>
#include <darling/emulation/common/base.h>
#include <darling/emulation/conversion/dirent/getdirentries.h>
#include <darling/emulation/conversion/errno.h>
#include <darling/emulation/conversion/fcntl/open.h>
#include <darling/emulation/linux_premigration/linux-syscalls/linux.h>
#include <darling/emulation/xnu_syscall/bsd/impl/fcntl/open.h>
#include <darling/emulation/xnu_syscall/bsd/impl/unistd/read.h>
#include <darling/emulation/xnu_syscall/bsd/impl/unistd/write.h>
#include <darling/emulation/xnu_syscall/bsd/impl/unistd/close.h>
#include <darling/emulation/xnu_syscall/bsd/impl/unistd/pipe.h>
#include <darling/emulation/xnu_syscall/bsd/impl/unistd/dup2.h>
#include <darling/emulation/xnu_syscall/bsd/impl/unistd/dup.h>
#include <darling/emulation/xnu_syscall/bsd/impl/unistd/getuid.h>
#include <darling/emulation/xnu_syscall/bsd/impl/unistd/getgid.h>
#include <darling/emulation/xnu_syscall/bsd/impl/unistd/setuid.h>
#include <darling/emulation/xnu_syscall/bsd/impl/unistd/setgid.h>
#include <darling/emulation/xnu_syscall/bsd/impl/unistd/setpgid.h>
#include <darling/emulation/xnu_syscall/bsd/impl/unistd/setsid.h>
#include <darling/emulation/xnu_syscall/bsd/impl/signal/sigaction.h>
#include <darling/emulation/xnu_syscall/bsd/impl/signal/sigprocmask.h>
#include <darling/emulation/xnu_syscall/bsd/impl/signal/kill.h>
#include <darling/emulation/xnu_syscall/bsd/impl/process/wait4.h>
#include <darling/emulation/xnu_syscall/bsd/impl/process/waitid.h>
#include <darling/emulation/conversion/process/wait4.h>
#include <darling/emulation/xnu_syscall/bsd/impl/misc/ptrace.h>
#include <darling/emulation/conversion/duct_errno.h>
#include <darling/emulation/other/mach/lkm.h>
#include <darling/emulation/common/guarded/table.h>
#include <darling/emulation/common/simple.h>
#include <darling/emulation/xnu_syscall/bsd/impl/process/fork.h>
#include <darling/emulation/xnu_syscall/bsd/impl/unistd/getpid.h>
#include <darling/emulation/xnu_syscall/bsd/impl/unistd/chdir.h>
#include <darling/emulation/xnu_syscall/bsd/impl/unistd/fchdir.h>
#include <darling/emulation/xnu_syscall/bsd/impl/fcntl/fcntl.h>
#include <darling/emulation/xnu_syscall/bsd/impl/misc/fileport_makefd.h>
#include <darling/emulation/xnu_syscall/bsd/impl/dirent/getdirentries.h>
#include <darling/emulation/xnu_syscall/bsd/helper/misc/binpref.h>

#include <darlingserver/rpc.h>

#ifndef _POSIX_SPAWN_DISABLE_ASLR
#define _POSIX_SPAWN_DISABLE_ASLR 0x0100
#endif

#define LINUX_ADDR_NO_RANDOMIZE 0x40000


static void close_fileport_fds(const int* fds, size_t count)
{
	for (size_t i = 0; i < count; i++)
	{
		if (fds[i] >= 0)
			close_internal(fds[i]);
	}
}

// How long a parent waits for a child spawned with POSIX_SPAWN_START_SUSPENDED to stop (milliseconds, roughly).
#define START_SUSPENDED_WAIT_MS 10000

// XNU's posix_spawn() returns after the image is activated and, with POSIX_SPAWN_START_SUSPENDED, after the child is
// suspended (bsd/kern/kern_exec.c, posix_spawn() calls exec_activate_image() and then returns; exec_mach_imgact()
// suspends the task, 1651-1660). The child's task is the one task_for_pid() returns from then on. Here the exec pipe
// closes at execve(), before the new image checks in with darlingserver, and darlingserver replaces the process' task at
// that check-in, which kills the old task's ports: a debugger that called task_for_pid() right after the spawn would get
// a port that dies under it. After its check-in the new image tells darlingserver that it is "stopped at start" and
// then stops itself (sigexc_setup()). The flag comes first, and a SIGCONT that reaches the child in between is dropped,
// so wait for the flag and then for Linux to show the stop (state T in /proc, which another waiter cannot consume the
// way it can a wait event). A flag that is back to false means the child stopped and was resumed already; if that
// happens between two polls, the "continued" event of the child shows it. Without /proc the Linux stop is not checked.
// How long a parent waits for the new image of a spawned child to check in (milliseconds, roughly).
#define EXEC_CHECKIN_WAIT_MS 10000

// What the forked child writes into the exec pipe: the PID version of its task just before execve(), and an error
// when the spawn fails. Nothing more arrives once execve() has closed the pipe.
enum { spawn_record_version = 1, spawn_record_error = 2 };
struct spawn_record { int32_t kind; int32_t value; };

// XNU's posix_spawn() returns after exec_activate_image(): the parent sees the new program from then on, under its new
// PID version, and an EVFILT_PROC watch added afterwards reports no NOTE_EXEC for it. Here the exec pipe closes at
// execve(), before the new image checks in with darlingserver, which replaces the process' task (and its PID version)
// at that check-in and reports NOTE_EXEC to the watchers present then. Wait until the task is no longer the one the
// forked child had, or the child is gone. A child that never gets there (stopped or traced before its check-in) is
// given up on after a while; the spawn still succeeded.
static void wait_for_exec_checkin(int pid, int32_t forked_version)
{
	struct { long tv_sec; long tv_nsec; } pause = { 0, 50000 };
	long waited_ns = 0;

	while (waited_ns < EXEC_CHECKIN_WAIT_MS * 1000000L)
	{
		uint8_t uuid[16];
		uint64_t unique_id, parent_unique_id;
		int32_t version;
		int exit_code;

		if (dserver_rpc_get_process_unique_identifiers(pid, uuid, &unique_id, &parent_unique_id, &version) != 0)
			return; // gone already
		if (version != forked_version)
			return;

		char state = tracee_proc_state(pid, &exit_code);
		if (state == 'Z' || state == 'X' || state == 0)
			return; // the new image died before its check-in

		LINUX_SYSCALL(__NR_nanosleep, &pause, NULL);
		waited_ns += pause.tv_nsec;
		if (pause.tv_nsec < 2000000)
			pause.tv_nsec *= 2;
	}
}

static long wait_for_stop_at_start(int pid)
{
	struct { long tv_sec; long tv_nsec; } ms = { 0, 1000000 };
	bool flag_seen = false;
	long ret = -ETIMEDOUT;

	for (int i = 0; i < START_SUSPENDED_WAIT_MS; i++)
	{
		bool stopped = false;
		int status = dserver_rpc_stopped_at_start(pid, &stopped);

		if (status == -LINUX_ESRCH)
			return 0; // gone already: its exit reports the rest, as for any spawned child
		if (status < 0)
		{
			ret = errno_linux_to_bsd(status);
			break;
		}
		if (stopped)
		{
			int exit_code;
			char state = tracee_proc_state(pid, &exit_code);

			if (state == 'T' || state == 't' || state == 'Z' || state == 0)
				return 0;
			flag_seen = true;
		}
		else if (flag_seen)
		{
			return 0;
		}
		else
		{
			// stopped and resumed between two polls: the flag is gone and the state is not T, but Linux still has the
			// "continued" event unless another waiter of the caller took it
			siginfo_t si = { 0 };

			if (sys_waitid_nocancel(1 /* P_PID */, pid, &si, BSD_WNOHANG | BSD_WCONTINUED | BSD_WNOWAIT) >= 0 && si.si_pid == pid)
				return 0;
		}
		LINUX_SYSCALL(__NR_nanosleep, &ms, NULL);
	}

	__simple_printf("posix_spawn: pid %d did not stop at its start (%ld)\n", pid, ret);
	// a spawn that reports an error leaves no child behind
	sys_kill(pid, SIGKILL, 1);
	sys_wait4_nocancel(pid, NULL, 0, NULL);
	return ret;
}

enum {
#if defined(__arm64__) || defined(__aarch64__)
	spawn_port_actions_max_size = 16384,
#else
	spawn_port_actions_max_size = 4096,
#endif
};

static int prepare_spawn_ports(const struct _posix_spawn_args_desc* desc, uint64_t* ticket)
{
	if (!desc || !desc->port_actions_size)
		return 0;

	const struct _posix_spawn_port_actions* actions = desc->port_actions;
	// XNU's kern_exec.c requires exactly one header plus the listed actions, up to one page.
	if (!actions || desc->port_actions_size < PS_PORT_ACTIONS_SIZE(1) ||
		desc->port_actions_size > spawn_port_actions_max_size)
		return -EINVAL;
	size_t payload_size = desc->port_actions_size - sizeof(*actions);
	if (actions->pspa_count < 1 || payload_size % sizeof(_ps_port_action_t) ||
		(size_t)actions->pspa_count != payload_size / sizeof(_ps_port_action_t))
		return -EINVAL;

		uint32_t names[(spawn_port_actions_max_size - sizeof(*actions)) / sizeof(_ps_port_action_t)];
		uint32_t registered[TASK_PORT_REGISTER_MAX];
		uint32_t bootstrap_count = 0;
		uint32_t registered_count = 0;
		bool has_exceptions = false;
		for (int i = 0; i < actions->pspa_count; ++i) {
			const _ps_port_action_t* action = &actions->pspa_actions[i];
			if (action->port_type == PSPA_SPECIAL && action->which == TASK_BOOTSTRAP_PORT) {
				names[bootstrap_count++] = action->new_port;
			} else if (action->port_type == PSPA_REGISTERED_PORTS) {
				if (registered_count == TASK_PORT_REGISTER_MAX) {
					return -EINVAL;
				}
				registered[registered_count++] = action->new_port;
			} else if (action->port_type == PSPA_EXCEPTION) {
				has_exceptions = true;
			}
		}

		if (bootstrap_count == 0 && registered_count == 0 && !has_exceptions) {
			return 0;
		}
		// Keep the relative order of both the bootstrap assignments and the registered slots.
		for (uint32_t i = 0; i < registered_count; ++i) {
			names[bootstrap_count + i] = registered[i];
		}
		int ret = dserver_rpc_spawn_ports_prepare(names, bootstrap_count, registered_count, ticket);
		for (int i = 0; ret == 0 && i < actions->pspa_count; ++i) {
			const _ps_port_action_t* action = &actions->pspa_actions[i];
			if (action->port_type == PSPA_EXCEPTION)
				ret = dserver_rpc_spawn_ports_add_exception(*ticket, action->mask, action->new_port,
					action->behavior, action->flavor);
		}
		return errno_linux_to_bsd(ret);
}

long sys_posix_spawn(int* pid, const char* path, const struct _posix_spawn_args_desc* desc,
		char** argvp, char** envp)
{
	int ret, my_pid;
	int pipe[2] = { -1, -1 };
	uint64_t ports_ticket = 0;
	int32_t spawning_tid = 0;
	bool replace = desc && desc->attrp && (desc->attrp->psa_flags & POSIX_SPAWN_SETEXEC);
	bool materialize_dataless;
	const bool* dataless_policy = NULL;
	if (desc && desc->attrp &&
			desc->attr_size >= offsetof(struct _posix_spawnattr, psa_options) + sizeof(desc->attrp->psa_options) &&
			(desc->attrp->psa_options & PSA_OPTION_DATALESS_IOPOLICY)) {
		if (desc->attr_size < offsetof(struct _posix_spawnattr, psa_dataless_iopolicy) + sizeof(desc->attrp->psa_dataless_iopolicy))
			return -EINVAL;
		int policy = desc->attrp->psa_dataless_iopolicy;
		if (policy != IOPOL_MATERIALIZE_DATALESS_FILES_DEFAULT &&
				policy != IOPOL_MATERIALIZE_DATALESS_FILES_OFF &&
				policy != IOPOL_MATERIALIZE_DATALESS_FILES_ON)
			return -EINVAL;
		materialize_dataless = policy == IOPOL_MATERIALIZE_DATALESS_FILES_ON;
		dataless_policy = &materialize_dataless;
	}

	const void* requirement = NULL;
	size_t requirement_size = 0;
	if (desc && desc->mac_extensions) {
		const char name[] = DSERVER_LAUNCH_REQUIREMENT_POLICY;
		const size_t header_size = offsetof(struct _posix_spawn_mac_policy_extensions, psmx_extensions);
		if (desc->mac_extensions_size < header_size)
			return -EINVAL;
		int count = desc->mac_extensions->psmx_count;
		if (count < 0 || (size_t)count > (desc->mac_extensions_size - header_size) / sizeof(_ps_mac_policy_extension_t))
			return -EINVAL;
		for (int i = 0; i < count; ++i) {
			const _ps_mac_policy_extension_t* extension = &desc->mac_extensions->psmx_extensions[i];
			if (__builtin_memcmp(extension->policyname, name, sizeof(name)) != 0)
				continue;
			if (requirement || !extension->datap || extension->datalen < 2 ||
					extension->datalen > DSERVER_LAUNCH_REQUIREMENT_MAX)
				return -EINVAL;
			requirement = extension->datap;
			requirement_size = (size_t)extension->datalen;
		}
	}

	size_t act_count = (desc && desc->file_actions) ? desc->file_actions->psfa_act_count : 0;
	int* fileport_fds = __builtin_alloca((act_count + 1) * sizeof(int));

	// As in XNU (bsd/kern/kern_exec.c, PSFA_FILEPORT_DUP2), a fileport is looked up in the spawning task's port
	// space. The forked child is a new darlingserver task with a port space of its own, so every fileport of a
	// dup2 action becomes a descriptor here; the child moves it into place and the parent closes it afterwards
	for (size_t i = 0; i < act_count; i++)
	{
		const _psfa_action_t* act = &desc->file_actions->psfa_act_acts[i];

		fileport_fds[i] = -1;
		if (act->psfaa_type != PSFA_FILEPORT_DUP2)
			continue;
		ret = sys_fileport_makefd(act->psfaa_fileport);
		if (ret < 0)
		{
			close_fileport_fds(fileport_fds, i);
			return ret;
		}
		fileport_fds[i] = ret;
	}

	ret = prepare_spawn_ports(desc, &ports_ticket);
	if (ret < 0)
		goto out;
	if (ports_ticket && !replace)
		spawning_tid = LINUX_SYSCALL0(__NR_gettid);

	if (replace)
		goto no_fork;

	ret = LINUX_SYSCALL(__NR_pipe2, pipe, LINUX_O_CLOEXEC);
	if (ret < 0)
		goto out;

	// we don't want to call user atfork callbacks, but we *do* want to call most
	// libsystem atfork callbacks to set up the environment for some of the calls we need
	// to make for the setup (e.g. dup2() file actions take libkqueue's locks, which only
	// the child callback resets)

	if (_darling_libkernel_functions && _darling_libkernel_functions->posix_spawn_prepare)
		_darling_libkernel_functions->posix_spawn_prepare();

	if ((my_pid = sys_fork()) == 0)
	{
		// child
		// close the reading side
		close_internal(pipe[0]);

		if (_darling_libkernel_functions && _darling_libkernel_functions->posix_spawn_child)
			_darling_libkernel_functions->posix_spawn_child();

		if (ports_ticket) {
			ret = errno_linux_to_bsd(dserver_rpc_spawn_ports_apply(spawning_tid, ports_ticket));
			if (ret < 0)
				goto fail;
		}

no_fork:
		if (desc && desc->attrp)
		{
			if (desc->attrp->psa_flags & POSIX_SPAWN_RESETIDS)
			{
				sys_setgid(sys_getgid());
				sys_setuid(sys_getuid());
			}
			if (desc->attrp->psa_flags & POSIX_SPAWN_SETPGROUP)
			{
				ret = sys_setpgid(0, desc->attrp->psa_pgroup);
				if (ret != 0)
					goto fail;
			}
			if (desc->attrp->psa_flags & POSIX_SPAWN_SETSIGMASK)
			{
				ret = sys_sigprocmask(3 /* SIG_SETMASK */, &desc->attrp->psa_sigmask, NULL);
				if (ret != 0)
					goto fail;
			}
			// As in XNU (bsd/kern/kern_exec.c, posix_spawn()): the new session, then the signals named in the
			// default set go back to SIG_DFL. (Of the Linux dispositions only SIGCHLD's ignore survives into the
			// new image; the others are reinstalled when it starts, so for them this resets Darling's own table.)
			if (desc->attrp->psa_flags & POSIX_SPAWN_SETSID)
			{
				ret = sys_setsid();
				if (ret < 0)
					goto fail;
			}
			if (desc->attrp->psa_flags & POSIX_SPAWN_SETSIGDEF)
			{
				for (int sig = 1; sig < 32; sig++)
				{
					struct bsd___sigaction dfl = { .sa_sigaction = XNU_SIG_DFL };

					if (!(desc->attrp->psa_sigdefault & (1u << (sig - 1))))
						continue;
					// SIGKILL and SIGSTOP have no disposition to reset
					if (sig == SIGKILL || sig == SIGSTOP)
						continue;
					ret = sys_sigaction(sig, &dfl, NULL);
					if (ret < 0)
						goto fail;
				}
			}
			if (desc->attrp->psa_flags & _POSIX_SPAWN_DISABLE_ASLR)
			{
				unsigned int pers = LINUX_SYSCALL(__NR_personality, 0xffffffff);
				if (!(pers & LINUX_ADDR_NO_RANDOMIZE))
				{
					pers |= LINUX_ADDR_NO_RANDOMIZE;
					LINUX_SYSCALL(__NR_personality, pers);
				}
			}
			if (desc->attrp->psa_flags & POSIX_SPAWN_START_SUSPENDED)
			{
				int status = dserver_rpc_stop_after_exec();
				if (status < 0) {
					__simple_printf("Failed to tell darlingserver to stop us after exec: %d", status);
					__simple_abort();
				}
			}

			if (desc->attrp->psa_flags & POSIX_SPAWN_CLOEXEC_DEFAULT) {
				// set O_CLOEXEC on everything
				int dir = sys_open_nocancel("/proc/self/fd", BSD_O_RDONLY, 0);
				char buf[4096];
				int len = 0;

				//__simple_kprintf("asked for cloexec default\n");

				if (dir < 0) {
					ret = dir;
					goto fail;
				}

				while ((len = LINUX_SYSCALL(__NR_getdents64, dir, buf, sizeof(buf))) > 0) {
					struct linux_dirent64* dirent = (struct linux_dirent64*)&buf[0];
					for (int i = 0; i < len; i += dirent->d_reclen, dirent = (struct linux_dirent64*)&buf[i]) {
						int fd = -1;

						//__simple_kprintf("dentry name: %s\n", dirent->d_name);
						if (dirent->d_name[0] == '.') {
							continue;
						}

						fd = __simple_atoi(dirent->d_name, NULL);

						// FIXME: pretty sure this should not be hardcoded
						if (fd == 1023) {
							// special commpage fd
							continue;
						}

						// Darling's own descriptors (the RPC socket and the
						// process lifetime pipe) are not the program's;
						// leave them as they are
						if (guard_table_check(fd, guard_flag_prevent_close)) {
							continue;
						}

						if (desc && desc->file_actions) {
							// if this FD is one that we're creating, don't set O_CLOEXEC on it
							for (size_t j = 0; j < desc->file_actions->psfa_act_count; j++) {
								const _psfa_action_t* act = &desc->file_actions->psfa_act_acts[j];
								int maybe_fd = act->psfaa_filedes;

								switch (act->psfaa_type) {
									case PSFA_DUP2:
									case PSFA_FILEPORT_DUP2:
										maybe_fd = act->psfaa_dup2args.psfad_newfiledes;
										// fall through

									case PSFA_OPEN:
									case PSFA_INHERIT:
										if (fd == maybe_fd) {
											maybe_fd = -1;
										}
										break;

									default:
										break;
								}

								// maybe_fd was set to -1, indicating the descriptors matched
								if (maybe_fd == -1) {
									fd = -1;
									break;
								}
							}
						}

						// fd was set to -1, indicating we should skip it
						if (fd == -1) {
							continue;
						}

						//__simple_kprintf("setting cloexec on %d\n", fd);

						ret = sys_fcntl_nocancel(fd, F_GETFD, 0);
						if (ret < 0) {
							close_internal(dir);
							goto fail;
						}

						ret = sys_fcntl_nocancel(fd, F_SETFD, ret | FD_CLOEXEC);
						if (ret < 0) {
							close_internal(dir);
							goto fail;
						}
					}
				}

				close_internal(dir);

				if (len < 0) {
					ret = len;
					goto fail;
				}
			}

			// TODO: other attributes (the CPU monitor, the apptype, the persona and the like)
		}
		if (desc && desc->file_actions)
		{
			int i;

			//__simple_kprintf("act count: %d\n", desc->file_actions->psfa_act_count);

			//sys_kill(sys_getpid(), SIGSTOP, 0);

			for (i = 0; i < desc->file_actions->psfa_act_count; i++)
			{
				const _psfa_action_t* act;

				act = &desc->file_actions->psfa_act_acts[i];

				if (act->psfaa_filedes == pipe[1] || ((act->psfaa_type == PSFA_DUP2 || act->psfaa_type == PSFA_FILEPORT_DUP2) && act->psfaa_dup2args.psfad_newfiledes == pipe[1]))
				{
					ret = sys_dup(pipe[1]);
					if (ret < 0)
						goto fail;

					close_internal(pipe[1]);
					pipe[1] = ret;
				}

				// a descriptor from a later fileport action must survive the actions before it
				int target = -1;
				if (act->psfaa_type == PSFA_DUP2 || act->psfaa_type == PSFA_FILEPORT_DUP2)
					target = act->psfaa_dup2args.psfad_newfiledes;
				else if (act->psfaa_type == PSFA_OPEN || act->psfaa_type == PSFA_CLOSE)
					target = act->psfaa_filedes;
				for (size_t j = 0; target >= 0 && j < act_count; j++)
				{
					if (fileport_fds[j] != target || j == (size_t) i)
						continue;
					ret = sys_dup(target);
					if (ret < 0)
						goto fail;
					close_internal(target);
					fileport_fds[j] = ret;
				}

				switch (act->psfaa_type)
				{
					case PSFA_CLOSE:
						//__simple_kprintf("closing %d\n", act->psfaa_filedes);
						ret = close_internal(act->psfaa_filedes);
						if (ret != 0)
							goto fail;
						break;

					case PSFA_DUP2:
						//__simple_kprintf("duping %d to %d\n", act->psfaa_filedes, act->psfaa_dup2args.psfad_newfiledes);
						ret = sys_dup2(act->psfaa_filedes, act->psfaa_dup2args.psfad_newfiledes);
						if (ret < 0)
							goto fail;
						break;

					case PSFA_OPEN:
					{
						//__simple_kprintf("opening %s to %d\n", act->psfaa_openargs.psfao_path, act->psfaa_filedes);
						ret = sys_open_nocancel(act->psfaa_openargs.psfao_path,
								act->psfaa_openargs.psfao_oflag, act->psfaa_openargs.psfao_mode);
						if (ret < 0)
							goto fail;

						if (ret != act->psfaa_filedes)
						{
							int fd = ret;
							ret = sys_dup2(ret, act->psfaa_filedes);

							// the descriptor open() picked is only a stepping stone; as in XNU, it does not stay in the child
							close_internal(fd);
							if (ret < 0)
								goto fail;
						}
						break;
					}

					case PSFA_CHDIR: {
						//__simple_kprintf("chdiring to %s\n", act->psfaa_chdirargs.psfac_path);
						ret = sys_chdir(act->psfaa_chdirargs.psfac_path);
						if (ret < 0) {
							goto fail;
						}
					} break;

					case PSFA_FCHDIR: {
						//__simple_kprintf("fchdiring to %d\n", act->psfaa_filedes);
						ret = sys_fchdir(act->psfaa_filedes);
						if (ret < 0) {
							goto fail;
						}
					} break;

					// unset CLOEXEC on this fd
					case PSFA_INHERIT: {
						//__simple_kprintf("inheriting %d\n", act->psfaa_filedes);
						ret = sys_fcntl_nocancel(act->psfaa_filedes, F_GETFD, 0);
						if (ret < 0) {
							goto fail;
						}
						ret = sys_fcntl_nocancel(act->psfaa_filedes, F_SETFD, ret & ~FD_CLOEXEC);
						if (ret < 0) {
							goto fail;
						}
					} break;

					case PSFA_FILEPORT_DUP2:
					{
						// the fileport became a descriptor in the parent; move it to the requested number
						int fd = fileport_fds[i];

						fileport_fds[i] = -1;
						if (fd == act->psfaa_dup2args.psfad_newfiledes)
						{
							// makefd closes its descriptors on exec; dup2 would have cleared that
							ret = sys_fcntl_nocancel(fd, F_SETFD, 0);
							if (ret < 0)
								goto fail;
							break;
						}
						ret = sys_dup2(fd, act->psfaa_dup2args.psfad_newfiledes);
						close_internal(fd);
						if (ret < 0)
							goto fail;
						break;
					}

					default:
						// an action this layer does not know must not be skipped silently: the child would run
						// with a descriptor table the caller did not ask for
						ret = -EINVAL;
						goto fail;
				}
			}

			//__simple_kprintf("act count (on finish): %d\n", desc->file_actions->psfa_act_count);
		}

		// The architectures the caller wants (posix_spawnattr_setbinpref_np), or else the exec affinity of this
		// process. mldr chooses the slice from them (__mldr_bprefs); a list none of whose entries is in a
		// universal binary fails the spawn here, as it fails in the kernel.
		char binprefs[64];
		cpu_type_t affinity_prefs[BINPREF_COUNT];
		const cpu_type_t* prefs = NULL;

		if (desc && desc->attrp && desc->attrp->psa_binprefs[0])
		{
			prefs = (const cpu_type_t*) desc->attrp->psa_binprefs;
			ret = binpref_check_file(path, prefs);
			if (ret < 0)
				goto fail;
		}
		else if (exec_affinity_prefs(affinity_prefs))
		{
			prefs = affinity_prefs;
		}

		if (prefs != NULL)
		{
			char** new_envp;
			int i, env_len = 0;
			static char* empty_envp[] = { NULL };

			if (envp == NULL)
				envp = empty_envp;

			while (envp[env_len])
				env_len++;
			env_len++; // terminating NULL

			// +1 for our new entry
			new_envp = (char**) __builtin_alloca((env_len + 1) * sizeof(char*));

			__simple_sprintf(binprefs, "__mldr_bprefs=%x,%x,%x,%x", prefs[0], prefs[1], prefs[2], prefs[3]);

			new_envp[0] = binprefs;
			for (i = 0; i < env_len; i++)
				new_envp[i+1] = envp[i];
			envp = new_envp;
		}

		if (!replace)
		{
			// the parent waits until the exec has replaced the task that has this PID version
			uint8_t uuid[16];
			uint64_t unique_id, parent_unique_id;
			struct spawn_record record = { spawn_record_version, 0 };

			if (dserver_rpc_get_process_unique_identifiers(sys_getpid(), uuid, &unique_id, &parent_unique_id, &record.value) == 0)
				sys_write_nocancel(pipe[1], &record, sizeof(record));
		}

		ret = sys_execve_with_spawn_options(path, (const char**)argvp, (const char**)envp,
			dataless_policy, replace ? ports_ticket : 0, requirement, requirement_size);
fail:
		if (replace)
		{
			// no_fork case: ret is already a BSD errno from sys_execve or local setup.
			goto out;
		}
		else
		{
			struct spawn_record record = { spawn_record_error, ret };
			sys_write_nocancel(pipe[1], &record, sizeof(record));
			// not sys_exit(): it runs the exit handlers of the host libraries, and the parent waits for this child
			LINUX_SYSCALL1(__NR_exit_group, 127);
			__builtin_unreachable();
		}
	}
	else
	{
		// parent
		int err;

		// close the writing side
		close_internal(pipe[1]);

		if (_darling_libkernel_functions && _darling_libkernel_functions->posix_spawn_parent)
			_darling_libkernel_functions->posix_spawn_parent();

		if (my_pid < 0)
		{
			ret = my_pid;
			close_internal(pipe[0]);
			goto out;
		}

		if (pid != NULL)
			*pid = my_pid;

		// records until execve() closes the pipe: the forked task's PID version, or an error
		bool have_version = false;
		bool child_failed = false;
		int32_t forked_version = 0;
		ret = 0;
		for (;;)
		{
			struct spawn_record record;
			long bytes;
			do {
				bytes = sys_read_nocancel(pipe[0], &record, sizeof(record));
			} while (bytes == -EINTR);
			if (bytes < 0)
			{
				ret = (int)bytes;
				break;
			}
			if (bytes != sizeof(record))
				break;
			if (record.kind == spawn_record_error)
			{
				ret = record.value;
				child_failed = true;
				break;
			}
			if (record.kind == spawn_record_version)
			{
				have_version = true;
				forked_version = record.value;
			}
		}
		close_internal(pipe[0]);

		if (ret == 0 && have_version)
			wait_for_exec_checkin(my_pid, forked_version);

		// As in XNU, a spawn that fails in the child leaves none to wait for, and *pid keeps its pid. Only the error record
		// says that the child is exiting: after a failed read it may be running the new program.
		if (child_failed) {
			while (sys_wait4_nocancel(my_pid, NULL, 0, NULL) == -EINTR)
				;
		}

		if (ret == 0 && desc && desc->attrp && (desc->attrp->psa_flags & POSIX_SPAWN_START_SUSPENDED))
		{
			ret = wait_for_stop_at_start(my_pid);
			// the child was reaped on failure: its pid means nothing to the caller
			if (ret != 0 && pid != NULL)
				*pid = 0;
		}
	}

out:
	if (ports_ticket)
		dserver_rpc_spawn_ports_cancel(ports_ticket);
	close_fileport_fds(fileport_fds, act_count);
	return ret;
}
