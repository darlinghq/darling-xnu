// The Network Extension Control Policy calls (syscalls 501, necp_open, and 502, necp_client_action) are not
// provided. They must fail with ENOSYS, as the xnu syscall table lists them for a kernel built without that
// facility, and must not print an "Unimplemented syscall" report: a program that asks for a NECP descriptor
// again and again would otherwise write one line per call. libsystem_kernel writes that report to descriptor 1,
// so that is the descriptor watched here. A number beyond the BSD table keeps being reported, which shows the
// watch works. Each call is made through syscall() and through its libsystem_kernel wrapper.
// (macOS itself provides the facility: this test pins Darling's answer.)
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define SYS_NECP_OPEN 501
#define SYS_NECP_CLIENT_ACTION 502
#define UNKNOWN_BSD_NUMBER 4000 // beyond the end of the BSD syscall table

extern int syscall(int number, ...);
extern int necp_open(int flags);
extern int necp_client_action(int necp_fd, uint32_t action, uint8_t* client_id, size_t client_id_len, uint8_t* buffer, size_t buffer_size);

static uint8_t client_id[16];
static uint8_t buffer[16];

static int call_syscall_necp_open(void) { return syscall(SYS_NECP_OPEN, 0); }
static int call_syscall_necp_client_action(void) { return syscall(SYS_NECP_CLIENT_ACTION, 0, 0, client_id, sizeof(client_id), buffer, sizeof(buffer)); }
static int call_wrapper_necp_open(void) { return necp_open(0); }
static int call_wrapper_necp_client_action(void) { return necp_client_action(0, 0, client_id, sizeof(client_id), buffer, sizeof(buffer)); }
static int call_unknown_number(void) { return syscall(UNKNOWN_BSD_NUMBER, 0); }

static void expect(int condition, const char* what)
{
	if (!condition) {
		printf("FAIL: %s (errno %d)\n", what, errno);
		exit(1);
	}
}

// Runs call() with descriptor 1 redirected to a scratch file; returns the number of bytes written to it.
static long report_bytes(int (*call)(void), int* result, int* error)
{
	char path[] = "/tmp/necp-syscalls-XXXXXX";
	int scratch = mkstemp(path);
	expect(scratch >= 0, "scratch file");
	fflush(stdout);
	int saved = dup(1);
	expect(saved >= 0, "dup stdout");
	expect(dup2(scratch, 1) == 1, "redirect stdout");

	errno = 0;
	*result = call();
	*error = errno;

	expect(dup2(saved, 1) == 1, "restore stdout");
	close(saved);
	long bytes = lseek(scratch, 0, SEEK_END);
	close(scratch);
	unlink(path);
	return bytes;
}

int main(void)
{
	int (*necp_calls[])(void) = {
		call_syscall_necp_open, call_syscall_necp_client_action, call_wrapper_necp_open, call_wrapper_necp_client_action,
	};
	for (unsigned i = 0; i < sizeof(necp_calls) / sizeof(necp_calls[0]); i++) {
		for (int repeat = 0; repeat < 3; repeat++) {
			int result, error;
			long bytes = report_bytes(necp_calls[i], &result, &error);
			expect(result == -1 && error == ENOSYS, "a NECP call fails with ENOSYS");
			expect(bytes == 0, "a NECP call reports nothing");
		}
	}

	// the report for a number beyond the BSD table is kept
	int result, error;
	long bytes = report_bytes(call_unknown_number, &result, &error);
	expect(result == -1 && error == ENOSYS, "an unknown BSD number fails with ENOSYS");
	expect(bytes > 0, "an unknown BSD number is still reported");

	printf("PASS: NECP calls fail with ENOSYS silently\n");
	return 0;
}
