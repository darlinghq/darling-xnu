// Exercise the production read/pread/readlinkat handlers, dispatcher and BPF read
// entry point. The scripted native boundary records arguments and results;
// it does not access the buffer or attempt a multigigabyte transfer.
#include <errno.h>
#include <limits.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <darling/emulation/common/base.h>
#include <darling/emulation/conversion/common_at.h>
#include <darling/emulation/conversion/duct_errno.h>
#include <darling/emulation/linux_premigration/linux-syscalls/linux.h>
#include <darling/emulation/linux_premigration/vchroot_expand.h>
#include <darling/emulation/xnu_syscall/bsd/bsd_syscall_table.h>
#include <darling/emulation/xnu_syscall/bsd/helper/bpf/bpf_device.h>
#include <darling/emulation/xnu_syscall/bsd/impl/misc/syscall.h>
#include <darling/emulation/xnu_syscall/bsd/impl/unistd/read.h>
#include <darling/emulation/xnu_syscall/bsd/impl/unistd/pread.h>
#include <darling/emulation/xnu_syscall/bsd/impl/unistd/readlinkat.h>

void* __bsd_syscall_table[BSD_SYSCALL_TABLE_SIZE] = {
	[3] = sys_read, [153] = sys_pread,
	[396] = sys_read_nocancel, [414] = sys_pread_nocancel,
	[473] = sys_readlinkat,
};

// Keep the hook active even for ordinary descriptors, exercising its fallback.
volatile int bpf_device_fd_count = 1;
static long arguments[4], native_result;
static int native_number, native_calls, cancelable_calls, cancel_checks, conversions;
static unsigned checks, failures, bpf_reads, releases;
static uint32_t bpf_count;
static bool bpf_descriptor;
struct bpf_desc { int unused; };
static struct bpf_desc descriptor;

static struct bpf_desc* desc_lookup(int fd)
{
	return fd == 9 && bpf_descriptor ? &descriptor : NULL;
}

static void desc_release(struct bpf_desc* d) { (void)d; ++releases; }

static long bpf_read(int fd, struct bpf_desc* d, uint8_t* buf, uint32_t len)
{
	(void)fd; (void)d; (void)buf;
	++bpf_reads;
	bpf_count = len;
	return 7;
}

// Use the selected revision's real signature and narrowing guard.
#include BPF_DEVICE_READ_INC

long linux_syscall(long a1, long a2, long a3, long a4, long a5, long a6, int nr)
{
	(void)a5; (void)a6;
	++native_calls;
	native_number = nr;
	arguments[0] = a1; arguments[1] = a2; arguments[2] = a3; arguments[3] = a4;
	return native_result;
}

long pthread_cancelable_syscall_restart(long a1, long a2, long a3,
	long a4, long a5, long a6, int nr)
{
	++cancelable_calls;
	return linux_syscall(a1, a2, a3, a4, a5, a6, nr);
}

bool pthread_testcancel_presyscall(void) { ++cancel_checks; return false; }
int errno_linux_to_bsd(int error)
{
	++conversions;
	return error == -LINUX_EOVERFLOW ? -84 : error;
}
long __real_ioctl(int fd, int request, void* argument)
{
	(void)fd; (void)request; (void)argument;
	return -LINUX_ENOTTY;
}
long __unknown_syscall(int number, ...) { (void)number; return -LINUX_ENOSYS; }

// Path preparation is outside this fixture; use an ordinary directory descriptor.
int atfd(int fd) { return fd; }
int vchroot_expand(struct vchroot_expand_args* args) { (void)args; return 0; }

static void reset(long result, bool bpf)
{
	native_calls = cancelable_calls = cancel_checks = conversions = 0;
	bpf_reads = releases = 0;
	native_result = result;
	bpf_descriptor = bpf;
}

static void check(bool condition, const char* name, int number)
{
	++checks;
	if (!condition) {
		++failures;
		printf("FAIL: %s (syscall %d)\n", name, number);
	}
}

int main(void)
{
	static const struct { int number; bool positional, cancelable; } entries[] = {
		{3, false, true}, {153, true, true},
		{396, false, false}, {414, true, false},
	};
	const size_t wide = (UINT64_C(1) << 32) + 17;
	const struct { size_t count; long result; const char* name; } cases[] = {
		{17, 7, "ordinary native dispatch"},
		{wide, (long)INT_MAX + 1, "native count and result width"},
		{17, -LINUX_EOVERFLOW, "native errno conversion"},
	};
	const uintptr_t offset = (UINT64_C(1) << 40) + 23;
	char buffer;
	for (unsigned entry = 0; entry < 4; ++entry) {
		for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
			reset(cases[i].result, false);
			long result = sys_syscall(entries[entry].number, 9,
				(uintptr_t)&buffer, cases[i].count, offset, 0, 0);
			check(native_calls == 1 && arguments[0] == 9 &&
				arguments[1] == (long)&buffer && (size_t)arguments[2] == cases[i].count &&
				native_number == (entries[entry].positional ? __NR_pread64 : __NR_read) &&
				(!entries[entry].positional || (uintptr_t)arguments[3] == offset) &&
				cancel_checks == entries[entry].cancelable &&
				cancelable_calls == entries[entry].cancelable &&
				conversions == (cases[i].result < 0) && bpf_reads == 0 && releases == 0 &&
				result == (cases[i].result < 0 ? -84 : cases[i].result),
				cases[i].name, entries[entry].number);
		}
	}
	for (unsigned entry = 0; entry < 4; entry += 2) {
		for (unsigned large = 0; large < 2; ++large) {
			reset(0, true);
			long result = sys_syscall(entries[entry].number, 9,
				(uintptr_t)&buffer, large ? wide : 17, 0, 0, 0);
			check(result == (large ? -EINVAL : 7) && native_calls == 0 &&
				bpf_reads == !large && (large || bpf_count == 17) && releases == 1 &&
				conversions == 0 && cancel_checks == entries[entry].cancelable &&
				cancelable_calls == 0, large ? "BPF oversized count rejection" :
				"BPF ordinary forwarding", entries[entry].number);
		}
	}
	const struct { size_t count; long result; const char* name; } link_cases[] = {
		{17, 7, "readlinkat ordinary forwarding"},
		{wide, 7, "readlinkat count width"},
		{17, -LINUX_EOVERFLOW, "readlinkat errno conversion"},
	};
	for (unsigned i = 0; i < sizeof(link_cases) / sizeof(link_cases[0]); ++i) {
		reset(link_cases[i].result, false);
		long result = sys_syscall(473, 57, (uintptr_t)"link",
			(uintptr_t)&buffer, link_cases[i].count, 0, 0);
		check(native_calls == 1 && native_number == __NR_readlinkat &&
			arguments[0] == 57 && arguments[2] == (long)&buffer &&
			(size_t)arguments[3] == link_cases[i].count &&
			cancel_checks == 0 && cancelable_calls == 0 && bpf_reads == 0 &&
			conversions == (link_cases[i].result < 0) &&
			result == (link_cases[i].result < 0 ? -84 : link_cases[i].result),
			link_cases[i].name, 473);
	}
	printf("read-count: %u checks, %u failures\n", checks, failures);
	return failures != 0;
}
