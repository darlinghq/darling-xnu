// The name of a thread, as pthread_getname_np() in the process, proc_pidinfo() with PROC_PIDTHREADINFO and
// PROC_PIDTHREADID64INFO, and thread_info() with THREAD_EXTENDED_INFO (which debuggers ask) report it: empty until the
// thread sets one with pthread_setname_np(), also for the main thread, and the same in all places afterwards. In a forked
// child the kernel has no name for the thread, while libpthread remembers it. A name of more than 63 bytes is refused
// with ENAMETOOLONG, and the old one stays.
//
// Passes on macOS and in Darling. Prints one PASS or FAIL line for each check; exits 0 if all passed.
//
// Copyright (C) 2026 Lubos Dolezel
#include <errno.h>
#include <libproc.h>
#include <mach/mach.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

static int failed;

// `own_expected` is the name libpthread remembers in the process, `expected` the one the kernel has.
static void check2(const char *what, const char *own_expected, const char *expected)
{
	char own[64] = "?";
	struct proc_threadinfo proc, by_id;
	thread_extended_info_data_t ext;
	thread_identifier_info_data_t ident;
	mach_msg_type_number_t count = THREAD_IDENTIFIER_INFO_COUNT;
	mach_port_t self = mach_thread_self();

	memset(&proc, 0, sizeof(proc));
	memset(&ext, 0, sizeof(ext));
	memset(&by_id, 0, sizeof(by_id));
	strcpy(proc.pth_name, "?");
	strcpy(by_id.pth_name, "?");
	strcpy(ext.pth_name, "?");
	pthread_getname_np(pthread_self(), own, sizeof(own));
	if (thread_info(self, THREAD_IDENTIFIER_INFO, (thread_info_t)&ident, &count) == KERN_SUCCESS) {
		proc_pidinfo(getpid(), PROC_PIDTHREADINFO, ident.thread_handle, &proc, sizeof(proc));
		proc_pidinfo(getpid(), PROC_PIDTHREADID64INFO, ident.thread_id, &by_id, sizeof(by_id));
	}
	count = THREAD_EXTENDED_INFO_COUNT;
	thread_info(self, THREAD_EXTENDED_INFO, (thread_info_t)&ext, &count);
	mach_port_deallocate(mach_task_self(), self);

	int ok = !strcmp(own, own_expected) && !strcmp(proc.pth_name, expected)
		&& !strcmp(by_id.pth_name, expected) && !strcmp(ext.pth_name, expected);
	printf("%s %s: pthread '%s', proc_pidinfo '%s' and '%s', thread_info '%s'\n", ok ? "PASS" : "FAIL", what, own,
		proc.pth_name, by_id.pth_name, ext.pth_name);
	failed |= !ok;
}

static void check(const char *what, const char *expected)
{
	check2(what, expected, expected);
}

static void *thread(void *arg)
{
	(void)arg;
	check("second thread, no name", "");
	pthread_setname_np("worker with a name longer than sixteen");
	check("second thread, name set", "worker with a name longer than sixteen");
	return NULL;
}

int main(void)
{
	pthread_t t;

	setvbuf(stdout, NULL, _IONBF, 0);

	check("main thread, no name", "");
	pthread_create(&t, NULL, thread, NULL);
	pthread_join(t, NULL);
	pthread_setname_np("main name");
	check("main thread, name set", "main name");
	pid_t pid = fork();
	if (pid == 0) {
		failed = 0;
		check2("main thread of a forked child", "main name", "");
		_exit(failed);
	}
	int status = 1;
	waitpid(pid, &status, 0);
	failed |= status != 0;

	char name[65];
	memset(name, 'n', sizeof(name));
	name[64] = 0;
	int error = pthread_setname_np(name);
	printf("%s 64 bytes: %d\n", error == ENAMETOOLONG || (error == -1 && errno == ENAMETOOLONG) ? "PASS" : "FAIL", error);
	check("main thread, after the refused name", "main name");
	name[63] = 0;
	pthread_setname_np(name);
	check("main thread, 63 bytes", name);
	pthread_setname_np("");
	check("main thread, name cleared", "");
	return failed;
}
