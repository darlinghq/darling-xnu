#include <darling/emulation/xnu_syscall/bsd/helper/xattr/rsrc_fork.h>
#include <darling/emulation/xnu_syscall/bsd/impl/process/execve.h>
#include <darling/emulation/xnu_syscall/bsd/impl/process/execve_classic.h>
#include <darling/emulation/xnu_syscall/bsd/impl/process/execve_iigs.h>

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include <errno.h>

#include <mach-o/loader.h>
#include <mach-o/fat.h>

// Older Mach-O headers do not define the 64-bit universal file magics.
#ifndef FAT_MAGIC_64
#define FAT_MAGIC_64 0xcafebabfu
#endif
#ifndef FAT_CIGAM_64
#define FAT_CIGAM_64 0xbfbafecau
#endif

#include <darling/emulation/common/base.h>
#include <darling/emulation/common/linux_abi.h>
#include <darling/emulation/conversion/errno.h>
#include <darling/emulation/conversion/duct_errno.h>
#include <darling/emulation/conversion/fcntl/fcntl.h>
#include <darling/emulation/conversion/fcntl/open.h>
#include <darling/emulation/conversion/stat/common.h>
#include <darling/emulation/linux_premigration/linux-syscalls/linux.h>
#include <darling/emulation/xnu_syscall/bsd/impl/fcntl/open.h>
#include <darling/emulation/xnu_syscall/bsd/impl/unistd/read.h>
#include <darling/emulation/xnu_syscall/bsd/impl/unistd/close.h>
#include <darling/emulation/xnu_syscall/bsd/impl/unistd/lseek.h>
#include <darling/emulation/xnu_syscall/bsd/impl/unistd/readlink.h>
#include <darling/emulation/linux_premigration/signal/sigexc.h>
#include <darling/emulation/other/mach/lkm.h>
#include <darling/emulation/linux_premigration/vchroot_expand.h>
#include <darling/emulation/common/bsdthread/per_thread_wd.h>
#include <darling/emulation/common/simple.h>
#include <darling/emulation/linux_premigration/elfcalls_wrapper.h>
#include <darling/emulation/xnu_syscall/bsd/impl/unistd/write.h>
#include <darling/emulation/xnu_syscall/bsd/helper/misc/nofile_limit.h>
#include <darling/emulation/xnu_syscall/bsd/helper/misc/host_platform.h>
#include <darling/emulation/xnu_syscall/bsd/helper/misc/binpref.h>

#include <darlingserver/rpc.h>


#undef memcpy
#include <darling/emulation/linux_premigration/resources/dserver-rpc-defs.h>
extern bool isspace(char c);
extern char *getenv(const char *name);

extern void _xtrace_execve_inject(const char*** envp_ptr);

static inline bool istext(char c)
{
	return c >= 0x20 && c < 0x7F;
}

static bool env_has_name(const char* entry, const char* name)
{
	size_t i = 0;
	for (; name[i]; i++)
		if (entry[i] != name[i])
			return false;
	return entry[i] == '=';
}

static const char* env_value(const char** envp, const char* name)
{
	if (!envp)
		return NULL;
	for (int i = 0; envp[i]; i++)
	{
		if (env_has_name(envp[i], name))
			return envp[i] + strlen(name) + 1;
	}
	return NULL;
}

// The host path of a launcher in the prefix; false if it is not installed.
static bool find_launcher(struct vchroot_expand_args* launcher, const char* path)
{
	int fd;

	launcher->flags = VCHROOT_FOLLOW;
	launcher->dfd = get_perthread_wd();
	strcpy(launcher->path, path);
	if (vchroot_expand(launcher) < 0)
		return false;
	fd = sys_open_nocancel(path, BSD_O_RDONLY, 0);
	if (fd < 0)
		return false;
	close_internal(fd);
	return true;
}

static bool env_append(char* out, size_t size, size_t* pos, const char* text, size_t length)
{
	if (length >= size - *pos)
		return false;
	memcpy(out + *pos, text, length);
	*pos += length;
	out[*pos] = '\0';
	return true;
}

// Android only (host_platform_is_android()); on any other host this does
// nothing and the environment is passed on unchanged.
//
// A Darwin program started on Android has to be able to load the host
// libraries mldr opens. They sit in the directory of mldr (an application's
// native library directory) and in the library directory of the Termux-style
// prefix, which the environment names with TERMUX_PREFIX or PREFIX (or which
// lies next to HOME). mldr keeps the LD_LIBRARY_PATH of Darwin programs, so
// it is set in the environment of the program that is being started. The
// value the program was given is kept after ours.
//
// Fills out with "LD_LIBRARY_PATH=..." and returns 1, or returns 0 when there
// is nothing to add.
static int android_ld_library_path(char* out, size_t size, const char* mldr_path, const char** envp)
{
	static const char variable[] = "LD_LIBRARY_PATH=";
	size_t pos = 0;
	size_t mldr_dir_length = 0;
	bool have_entry = false;

	if (!host_platform_is_android())
		return 0;

	for (size_t i = 0; mldr_path[i]; i++)
		if (mldr_path[i] == '/')
			mldr_dir_length = i;

	out[0] = '\0';
	if (!env_append(out, size, &pos, variable, sizeof(variable) - 1))
		return 0;

	if (mldr_dir_length > 0)
	{
		if (!env_append(out, size, &pos, mldr_path, mldr_dir_length))
			return 0;
		have_entry = true;
	}

	const char* prefix = env_value(envp, "TERMUX_PREFIX");
	if (!prefix || !prefix[0])
		prefix = env_value(envp, "PREFIX");

	char lib[4096];
	size_t lib_length = 0;
	lib[0] = '\0';
	if (prefix && prefix[0])
	{
		if (!env_append(lib, sizeof(lib), &lib_length, prefix, strlen(prefix)) ||
				!env_append(lib, sizeof(lib), &lib_length, "/lib", 4))
			lib[0] = '\0';
	}
	else
	{
		const char* home = env_value(envp, "HOME");
		if (home && home[0])
		{
			if (!env_append(lib, sizeof(lib), &lib_length, home, strlen(home)) ||
					!env_append(lib, sizeof(lib), &lib_length, "/../usr/lib", 11))
				lib[0] = '\0';
		}
	}

	if (lib[0] && LINUX_SYSCALL(__NR_faccessat, LINUX_AT_FDCWD, lib, 0, 0) == 0)
	{
		if ((have_entry && !env_append(out, size, &pos, ":", 1)) ||
				!env_append(out, size, &pos, lib, lib_length))
			return 0;
		have_entry = true;
	}

	if (!have_entry)
		return 0;

	const char* existing = env_value(envp, "LD_LIBRARY_PATH");
	if (existing && existing[0])
	{
		if (!env_append(out, size, &pos, ":", 1) || !env_append(out, size, &pos, existing, strlen(existing)))
			return 0;
	}
	return 1;
}

// Only for owned native descriptors. Leave the original available for cleanup
// if duplication fails, and preserve the checkout pipe's close-on-exec flag.
static int relocate_exec_pipe_descriptor(int* descriptor)
{
	if (*descriptor >= 3)
		return 0;

	int replacement;
	do {
		replacement = LINUX_SYSCALL(__NR_fcntl, *descriptor, LINUX_F_DUPFD_CLOEXEC, 3);
	} while (replacement == -LINUX_EINTR);
	if (replacement < 0)
		return replacement;

	close_internal(*descriptor);
	*descriptor = replacement;
	return 0;
}

long sys_execve_with_spawn_options(const char* fname, const char** argvp, const char** envp,
		const bool* materialize, uint64_t ports_ticket, const void* requirement, size_t requirement_size, bool disclaim)
{
	int ret;
	static const char* empty_envp[] = { NULL };

	// a null environment pointer means an empty environment (Linux accepts it
	// too), and the code below walks the array
	if (envp == NULL)
		envp = empty_envp;

	struct vchroot_expand_args vc;
	char mldr_path[4096];
	uint64_t mldr_path_length;
	const char* path_to_exec = vc.path;
	// referenced from the new environment until the execve below, so they
	// must not be scoped to the block that fills them in
	char mldr_lifetime_pipe_env[32] = { '\0' };
	char mldr_nofile_env[48] = { '\0' };
	char android_ld_env[3 * 4096] = { '\0' };
	char mldr_bprefs_env[64] = { '\0' };
	char classic_process_path_env[4096 + 16] = { '\0' };

	ret = dserver_rpc_mldr_path(mldr_path, sizeof(mldr_path), &mldr_path_length);
	if (ret < 0) {
		return errno_linux_to_bsd(ret);
	}

	vc.flags = VCHROOT_FOLLOW;
	vc.dfd = get_perthread_wd();

	strcpy(vc.path, fname);

	ret = vchroot_expand(&vc);
	if (ret < 0)
		return errno_linux_to_bsd(ret);

	char shebang[256];
	int fd = sys_open_nocancel(fname, BSD_O_RDONLY, 0);
	if (fd < 0)
		return fd;

	ret = sys_read_nocancel(fd, shebang, sizeof(shebang));
	if (ret < 0) {
		close_internal(fd);
		return ret;
	}

	bool is_script = false;
	bool is_macho = false;
	bool is_classic = false;
	bool is_iigs = false;
	struct vchroot_expand_args launcher;
	const char* classic_argvp[3]; // referenced until the execve below

	if (ret >= 4) {
		uint32_t head_magic = *(uint32_t*)shebang;
		is_macho = head_magic == MH_MAGIC || head_magic == MH_CIGAM || head_magic == MH_MAGIC_64 || head_magic == MH_CIGAM_64 || head_magic == FAT_MAGIC || head_magic == FAT_CIGAM ||
			head_magic == FAT_MAGIC_64 || head_magic == FAT_CIGAM_64;
	}

	// A launch requirement is evaluated against the Mach-O image that is about to run, before an
	// interpreter or a host executable is chosen. Anything else cannot satisfy it.
	if (requirement_size != 0 && !is_macho) {
		LINUX_SYSCALL(__NR_kill, LINUX_SYSCALL(__NR_getpid), 9 /* Linux SIGKILL */);
		return -EPERM;
	}

	// DARLING EXTENSION (not macOS behaviour): a classic Mac OS application (a PEF container, or a file whose
	// resource fork has the code of a PowerPC or 68k application) is started through LaunchCFMApp, which is
	// what LaunchServices does on macOS, where exec of such a file fails. Only a file that is neither Mach-O,
	// fat nor a "#!" script and that would not run otherwise (its data fork is empty, binary, or a PEF
	// container whose tag happens to be text) is looked at. Without LaunchCFMApp (a build without PowerPC
	// emulation) nothing changes: the file fails with ENOEXEC, or runs as a script, as before.
	// Test: tests/ppc-cfm/check_exec_classic.sh
	if (!is_macho && execve_classic_candidate((const uint8_t*) shebang, ret)) {
		if (find_launcher(&launcher, EXECVE_CLASSIC_LAUNCHER))
			is_classic = execve_classic_app(fd, vc.dfd, vc.path, fname, (const uint8_t*) shebang, ret) != 0;
	}

	// DARLING EXTENSION (not macOS behaviour): an application of the Apple IIgs is started through LaunchIIgsApp, as LaunchServices
	// starts it. What begins as its load file does is neither Mach-O nor a script and has no text in its first four bytes.
	// Test: iigs_exec, tests/iigs/check_exec.py of Darling
	if (!is_macho && !is_classic && execve_iigs_candidate((const uint8_t*) shebang, ret, sys_lseek(fd, 0, 2 /* SEEK_END */))
			&& execve_iigs_app(vc.dfd, vc.path))
		is_iigs = find_launcher(&launcher, EXECVE_IIGS_LAUNCHER);

	close_internal(fd);

	if (is_classic) {
		// The launcher takes the application as its only argument (it exits with a usage error for more), and a classic
		// application has no command line, so the arguments of the caller after argv[0] are not passed on. Its
		// argv[0] stays the launcher's argv[0].
		classic_argvp[0] = argvp[0] != NULL ? argvp[0] : fname;
		classic_argvp[1] = fname;
		classic_argvp[2] = NULL;
		argvp = classic_argvp;

		// LaunchServices tells the process of a classic application where the application is in the environment variable
		// CFProcessPath (Core Foundation takes the process path, and so the main bundle, from it when it is set), because the process's
		// own executable is the launcher. A caller that set it keeps its value. Only an absolute path is passed on.
		if (fname[0] == '/' && strlen(fname) < 4096 && env_value(envp, "CFProcessPath") == NULL)
			__simple_snprintf(classic_process_path_env, sizeof(classic_process_path_env) - 1, "CFProcessPath=%s", fname);

		// from here on it is a Mach-O program, the launcher
		strcpy(vc.path, launcher.path);
		is_macho = true;
	}

	if (is_iigs) {
		// The launcher takes documents after the application, and the caller's arguments are those. "--" ends its options.
		int count = 0;
		while (argvp[count] != NULL)
			count++;
		const char** iigs_argvp = (const char**) __builtin_alloca(sizeof(void*) * (count + 4));
		int at = 0;
		iigs_argvp[at++] = count > 0 ? argvp[0] : fname;
		iigs_argvp[at++] = "--";
		iigs_argvp[at++] = fname;
		for (int i = 1; i < count; i++)
			iigs_argvp[at++] = argvp[i];
		iigs_argvp[at] = NULL;
		argvp = iigs_argvp;
		strcpy(vc.path, launcher.path);
		is_macho = true;
	}

	if (!is_classic && !is_iigs && ret < 4) {
		return -ENOEXEC;
	}

	if (!is_classic && !is_iigs)
	{
		is_script = shebang[0] == '#' && shebang[1] == '!';
		if (!is_script)
		{
			if (istext(shebang[0]) && istext(shebang[1]) && istext(shebang[2]) && istext(shebang[3]))
			{
				strcpy(shebang, "#!/bin/sh\n");
				is_script = true;
			}
		}
	}


	if (is_script)
	{
		char *nl, *interp, *arg;
		const char** modargvp;
		int i, j;

		nl = memchr(shebang, '\n', ret);
		if (!nl)
			return -ENOEXEC;

		*nl = '\0';
		for (i = 2; isspace(shebang[i]); i++)
			continue;

		interp = &shebang[i];

		for (i = 0; !isspace(interp[i]) && interp[i]; i++)
			continue;

		if (interp[i] == '\0')
			arg = NULL;
		else
			arg = &interp[i];

		if (arg != NULL)
		{
			*arg = '\0'; // terminate interp
			arg++;
			while (isspace(*arg) && *arg)
				arg++;
			if (*arg == '\0')
				arg = NULL; // no argument, just whitespace
		}

		// Count original arguments
		int orig_argc = 0;
		while (argvp[orig_argc])
			orig_argc++;

		// Allocate a new argvp: mldr_path, interp (vc.path), [arg], fname,
		// argvp[1..orig_argc-1], NULL. That is at most orig_argc + 4 entries,
		// or 5 when the caller passed an empty argv.
		modargvp = (const char**) __builtin_alloca(sizeof(void*) * (orig_argc + 5));

		i = 0;
		modargvp[i++] = mldr_path;
		modargvp[i++] = vc.path; // expanded later
		if (arg != NULL)
			modargvp[i++] = arg;
		modargvp[i++] = fname;

		// Append original arguments (skipping argvp[0])
		for (j = 1; j < orig_argc; j++)
			modargvp[i++] = argvp[j];
		modargvp[i++] = NULL;

		argvp = modargvp;

		// mldr finds out only after our image is gone, so look at the file here: the lookup, and the type, mode and size
		// tests of XNU's exec_check_permissions()
		vc.flags = VCHROOT_FOLLOW;
		strcpy(vc.path, interp);
		ret = vchroot_expand(&vc);
		if (ret < 0)
			return errno_linux_to_bsd(ret);

#ifdef __NR_newfstatat
		const long fstatat_nr = __NR_newfstatat;
#else
		const long fstatat_nr = __NR_fstatat64;
#endif
		struct linux_stat st;
		ret = LINUX_SYSCALL(fstatat_nr, LINUX_AT_FDCWD, vc.path, &st, 0);
		if (ret < 0)
			return errno_linux_to_bsd(ret);
		if ((st.st_mode & 0170000) != 0100000 /* S_IFREG */ || !(st.st_mode & 0111))
			return -EACCES;
		if (st.st_size == 0)
			return -ENOEXEC;

		// mldr runs the path after a '!' in its argv[0]
		char* followed = __builtin_alloca(strlen(mldr_path) + 2 + strlen(vc.path));
		strcpy(followed, mldr_path);
		strcat(followed, "!");
		strcat(followed, vc.path);

		vc.flags = 0;
		strcpy(vc.path, interp);

		ret = vchroot_expand(&vc);
		if (ret < 0)
			return errno_linux_to_bsd(ret);

		// mldr's plain open() takes the target of an absolute symlink from the host's root. If that does not reach the
		// file checked above, give mldr the followed path, and the program the name in the script, as XNU does.
		struct linux_stat opened;
		if (LINUX_SYSCALL(fstatat_nr, LINUX_AT_FDCWD, vc.path, &opened, 0) < 0 ||
				opened.st_dev != st.st_dev || opened.st_ino != st.st_ino)
		{
			modargvp[0] = followed;
			modargvp[1] = interp;
		}

		path_to_exec = mldr_path;
	} else if (is_macho) {
		const char** modargvp;
		char *buf;
		int len = 0;

		// count original arguments
		while (argvp[len++]);

		// allocate a new argvp and argv0
		modargvp = (const char**) __builtin_alloca(sizeof(void*) * (len+1));
		buf = __builtin_alloca(strlen(mldr_path) + 2 + strlen(vc.path));

		// set up the new argv0 (mldr path + "!" + executable path)
		strcpy(buf, mldr_path);
		strcat(buf, "!");
		strcat(buf, vc.path);
		modargvp[0] = buf;

		// append original arguments
		for (int i = 1; i < len+1; i++)
			modargvp[i] = argvp[i-1];

		argvp = modargvp;
		path_to_exec = mldr_path;
	}

	// set up the __mldr_sockpath env var if we're executing mldr
	if (is_script || is_macho) {
		const char** modenvp;
		char* buf;
		int len = 0;
		struct linux_sockaddr_un* server_socket_address = dserver_rpc_hooks_get_server_address();
		const char* server_socket_path = server_socket_address->sun_path;

		__simple_snprintf(mldr_lifetime_pipe_env, sizeof(mldr_lifetime_pipe_env) - 1, "__mldr_lifetime_pipe=%d", __dserver_get_process_lifetime_pipe());

		// RLIMIT_NOFILE survives execve; mldr hands it to the new image
		int have_nofile_env = nofile_limit_exec_env(mldr_nofile_env, sizeof(mldr_nofile_env) - 1);

		int add_android_ld = android_ld_library_path(android_ld_env, sizeof(android_ld_env), mldr_path, envp);

		// A caller that gave no architecture preferences of its own (posix_spawn does, and then the entry is
		// there already) starts the program with the exec affinity of this process
		cpu_type_t affinity_prefs[BINPREF_COUNT];
		int add_bprefs = env_value(envp, "__mldr_bprefs") == NULL && exec_affinity_prefs(affinity_prefs);
		if (add_bprefs)
			__simple_snprintf(mldr_bprefs_env, sizeof(mldr_bprefs_env) - 1, "__mldr_bprefs=%x,%x,%x,%x",
				affinity_prefs[0], affinity_prefs[1], affinity_prefs[2], affinity_prefs[3]);

		// count original env vars (handling NULL envp safely)
		if (envp) {
			while (envp[len]) len++;
		}

		// A child spawned with an explicit environment would otherwise map no split dyld cache
		static const char* const split_cache_keys[] = { "DYLD_SHARED_CACHE_SPLIT_DIR", "DYLD_SHARED_CACHE_SPLIT_POLICY" };
		const char* split_cache_env[2];
		int add_split_cache = 0;
		for (int k = 0; k < 2; k++) {
			const char* value = getenv(split_cache_keys[k]);
			if (!value || !value[0] || env_value(envp, split_cache_keys[k]))
				continue;
			char* entry = __builtin_alloca(strlen(split_cache_keys[k]) + strlen(value) + 2);
			strcpy(entry, split_cache_keys[k]);
			strcat(entry, "=");
			strcat(entry, value);
			split_cache_env[add_split_cache++] = entry;
		}

		const int add_process_path = classic_process_path_env[0] != '\0';
		const int new_env_count = (have_nofile_env ? 3 : 2) + add_android_ld + add_bprefs + add_process_path + add_split_cache;

		// allocate a new envp and env0, env1 (+1 for trailing NULL)
		modenvp = (const char**)__builtin_alloca(sizeof(void*) * (len + new_env_count + 1));
		buf = __builtin_alloca(strlen(server_socket_path) + sizeof("__mldr_sockpath="));

		// set up the new env0
		strcpy(buf, "__mldr_sockpath=");
		strcat(buf, server_socket_path);
		int env_idx = 0;
		modenvp[env_idx++] = buf;
		modenvp[env_idx++] = mldr_lifetime_pipe_env;
		if (add_android_ld)
			modenvp[env_idx++] = android_ld_env;
		if (have_nofile_env)
			modenvp[env_idx++] = mldr_nofile_env;
		if (add_bprefs)
			modenvp[env_idx++] = mldr_bprefs_env;
		if (add_process_path)
			modenvp[env_idx++] = classic_process_path_env;
		for (int k = 0; k < add_split_cache; k++)
			modenvp[env_idx++] = split_cache_env[k];

		// append original env vars
		if (envp) {
			for (int i = 0; i < len; i++)
			{
				// replaced by the entry that android_ld_library_path built from it
				if (add_android_ld && env_has_name(envp[i], "LD_LIBRARY_PATH"))
					continue;
				modenvp[env_idx++] = envp[i];
			}
		}
		modenvp[env_idx] = NULL;

		envp = modenvp;
	}

	// otherwise it's a Linux executable (ELF or something else binfmt handles);
	// this is the default

	linux_sigset_t set;
	set = (1ull << (SIGNAL_SIGEXC_SUSPEND-1));
	set |= (1ull << (SIGNAL_S2C-1));
	set |= (1ull << (SIGNAL_RESTARTABLE_SYNC-1));

	// darlingserver needs to know whether the execve completes successfully or not.
	// since pidfds don't notify on execve, we have to use a pipe with close-on-exec
	// that darlingserver will monitor. if it reads EOF, it knows the execve succeeded.
	// if it reads a single byte (that we send it), it knows the execve failed.

	int dserver_execve_pipe[2];

	// open a pipe with FD_CLOEXEC set
	ret = LINUX_SYSCALL(__NR_pipe2, dserver_execve_pipe, LINUX_O_CLOEXEC);
	if (ret < 0)
		return errno_linux_to_bsd(ret);

	// A closed standard stream can be reused by pipe2. Restore those slots
	// before checkout and keep both private endpoints above stdin/out/err.
	for (int endpoint = 0; endpoint < 2; ++endpoint) {
		ret = relocate_exec_pipe_descriptor(&dserver_execve_pipe[endpoint]);
		if (ret < 0) {
			close_internal(dserver_execve_pipe[0]);
			close_internal(dserver_execve_pipe[1]);
			return errno_linux_to_bsd(ret);
		}
	}

	// send a copy of the read end to the server (along with whether or not we're executing another Darling-managed binary)
	bool managed = is_script || is_macho;
	if (ports_ticket && !managed) {
		close_internal(dserver_execve_pipe[0]);
		close_internal(dserver_execve_pipe[1]);
		return -ENOTSUP;
	}
	// A program of the host is no process of the guest, so there is nothing to record. It starts all the same:
	// disclaiming only says who answers for the new program.
	if (!managed)
		disclaim = false;
	bool checkout_with_options = managed && (materialize || ports_ticket || requirement_size || disclaim);
	uint64_t exec_generation = 0;
	if (checkout_with_options)
		ret = dserver_rpc_spawn_exec_checkout(dserver_execve_pipe[0],
			materialize ? *materialize : -1, ports_ticket, (void*) requirement, requirement_size, disclaim, &exec_generation);
	else
		ret = dserver_rpc_checkout(dserver_execve_pipe[0], managed);
	if (ret < 0) {
		close_internal(dserver_execve_pipe[0]);
		close_internal(dserver_execve_pipe[1]);
		return errno_linux_to_bsd(ret);
	}

	// close the read end for ourselves
	close_internal(dserver_execve_pipe[0]);

	LINUX_SYSCALL(__NR_rt_sigprocmask, 0 /* LINUX_SIG_BLOCK */,
			&set, NULL, sizeof(linux_sigset_t));

	// mldr takes over the lifetime pipe named in __mldr_lifetime_pipe, so it
	// must survive the execve even if the program marked every descriptor
	// close-on-exec before exec'ing (APT does, for its download methods).
	if (is_script || is_macho) {
		int lifetime_pipe = __dserver_get_process_lifetime_pipe();
		if (lifetime_pipe >= 0)
			LINUX_SYSCALL(__NR_fcntl, lifetime_pipe, 2 /* F_SETFD */, 0);
	}

	// let xtrace inject itself into the execve, if necessary
	_xtrace_execve_inject(&envp);

#ifdef LINUX_ABI_GUEST_BIG_ENDIAN
	// The kernel reads the argument and environment vectors, arrays of pointers: it gets little-endian copies
	if (argvp != NULL)
	{
		int count = 0;
		while (argvp[count])
			count++;
		const char** copy = (const char**) __builtin_alloca(sizeof(void*) * (count + 1));
		memcpy(copy, argvp, sizeof(void*) * (count + 1));
		linux_le32_array(copy, count + 1);
		argvp = copy;
	}
	if (envp != NULL)
	{
		int count = 0;
		while (envp[count])
			count++;
		const char** copy = (const char**) __builtin_alloca(sizeof(void*) * (count + 1));
		memcpy(copy, envp, sizeof(void*) * (count + 1));
		linux_le32_array(copy, count + 1);
		envp = copy;
	}
#endif

	// the program that takes over sees what was written to open forks
	rsrc_fork_flush_all();
	ret = LINUX_SYSCALL(__NR_execve, path_to_exec, argvp, envp);
	if (ret < 0)
		ret = errno_linux_to_bsd(ret);

	// the execve failed; write to the write end of the pipe.
	// ignore errors.
	sys_write_nocancel(dserver_execve_pipe[1], "\x01", 1);
	close_internal(dserver_execve_pipe[1]);

	LINUX_SYSCALL(__NR_rt_sigprocmask, 1 /* LINUX_SIG_UNBLOCK */,
			&set, NULL, sizeof(linux_sigset_t));

	if (checkout_with_options)
		dserver_rpc_spawn_exec_cancel(exec_generation);
	return ret;
}

long sys_execve(const char* fname, const char** argvp, const char** envp)
{
	return sys_execve_with_spawn_options(fname, argvp, envp, NULL, 0, NULL, 0, false);
}
