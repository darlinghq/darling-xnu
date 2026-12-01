// restartable-ranges.c
// task_restartable_ranges_register / task_restartable_ranges_synchronize and objc_bp_assist_cfg_np are exported
// by libsystem_kernel (a native libobjc imports them) and follow the error codes of the MIG routines in
// osfmk/mach/restartable.defs and osfmk/kern/restartable.c. Run in a process that has not registered ranges
// before: registration is accepted once per task. Expected output: "PASS", exit 0.

#include <dlfcn.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <mach/mach.h>
#include <mach/message.h>
#include <mach/mig_errors.h>

typedef struct {
	uint64_t location;
	unsigned short length;
	unsigned short recovery_offs;
	unsigned int flags;
} range_t;

typedef kern_return_t (*register_fn)(task_t, range_t*, mach_msg_type_number_t);
typedef kern_return_t (*synchronize_fn)(task_t);

static int failures;

static void expect(const char* what, kern_return_t got, kern_return_t want)
{
	if (got != want) {
		printf("FAIL %s: kr=%d (%s), want %d (%s)\n", what, got, mach_error_string(got), want, mach_error_string(want));
		failures++;
	}
}

static volatile int stop;

static void* idle(void* arg)
{
	while (!stop)
		usleep(1000);
	return NULL;
}

int main(void)
{
	register_fn reg = (register_fn)dlsym(RTLD_DEFAULT, "task_restartable_ranges_register");
	synchronize_fn sync = (synchronize_fn)dlsym(RTLD_DEFAULT, "task_restartable_ranges_synchronize");
	if (!reg || !sync || !dlsym(RTLD_DEFAULT, "objc_bp_assist_cfg_np")) {
		printf("FAIL missing export: register=%p synchronize=%p objc_bp_assist_cfg_np=%p\n", (void*)reg, (void*)sync,
				dlsym(RTLD_DEFAULT, "objc_bp_assist_cfg_np"));
		return 1;
	}

	task_t self = mach_task_self();
	range_t one = { 0x100000, 16, 8, 0 };

	expect("null task", reg(MACH_PORT_NULL, &one, 1), MACH_SEND_INVALID_DEST);
	expect("not a task", reg(mach_host_self(), &one, 1), KERN_FAILURE);
	expect("no ranges", reg(self, &one, 0), KERN_INVALID_ARGUMENT);

	range_t many[65];
	for (int i = 0; i < 65; i++) {
		many[i] = (range_t){ 0x100000 + i * 0x100, 16, 8, 0 };
	}
	expect("65 ranges", reg(self, many, 65), MIG_ARRAY_TOO_LARGE);

	range_t bad = { 0x100000, 4097, 8, 0 };
	expect("length past a page", reg(self, &bad, 1), KERN_INVALID_ARGUMENT);
	bad = (range_t){ 0x100000, 16, 4097, 0 };
	expect("recovery offset past a page", reg(self, &bad, 1), KERN_INVALID_ARGUMENT);
	bad = (range_t){ 0x100000, 16, 8, 1 };
	expect("flags set", reg(self, &bad, 1), KERN_INVALID_ARGUMENT);
	bad = (range_t){ UINT64_MAX - 8, 16, 8, 0 };
	expect("end wraps", reg(self, &bad, 1), KERN_INVALID_ARGUMENT);
	bad = (range_t){ UINT64_MAX - 12, 8, 16, 0 };
	expect("recovery wraps", reg(self, &bad, 1), KERN_INVALID_ARGUMENT);
	range_t overlap[2] = { { 0x100000, 32, 8, 0 }, { 0x100010, 32, 8, 0 } };
	expect("overlap", reg(self, overlap, 2), KERN_INVALID_ARGUMENT);
	range_t order[2] = { { 0x100020, 32, 8, 0 }, { 0x100010, 32, 8, 0 } };
	expect("overlap, unsorted", reg(self, order, 2), KERN_INVALID_ARGUMENT);

	// a second thread blocks registration, and a failed registration does not use up the one allowed
	pthread_t thread;
	pthread_create(&thread, NULL, idle, NULL);
	usleep(50000);
	expect("register with a second thread", reg(self, &one, 1), KERN_NOT_SUPPORTED);
	stop = 1;
	pthread_join(thread, NULL);
	usleep(50000);

	expect("synchronize before registering", sync(self), KERN_SUCCESS);
	expect("synchronize null task", sync(MACH_PORT_NULL), MACH_SEND_INVALID_DEST);
	expect("synchronize not a task", sync(mach_host_self()), KERN_FAILURE);

	// adjacent ranges do not overlap, and a range may be as long as a page
	range_t good[2] = { { 0x100000, 4096, 4096, 0 }, { 0x101000, 32, 0, 0 } };
	expect("register", reg(self, good, 2), KERN_SUCCESS);
	expect("register again", reg(self, &one, 1), KERN_NOT_SUPPORTED);
	expect("synchronize", sync(self), KERN_SUCCESS);

	if (failures == 0)
		printf("PASS\n");
	return failures != 0;
}
