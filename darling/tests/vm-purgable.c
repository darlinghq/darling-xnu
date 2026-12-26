/*
 * mach_vm_purgable_control for this task and for a child: the answers that macOS and Darling share.
 * Before trap 11 was implemented every call returned KERN_FAILURE.
 * macOS also remembers the state (a later VM_PURGABLE_GET_STATE returns VM_PURGABLE_VOLATILE) and refuses memory
 * that was not allocated with VM_FLAGS_PURGABLE. Darling never discards the memory and does neither.
 *
 * cc -o vm-purgable vm-purgable.c && sudo ./vm-purgable
 * Without root, macOS refuses the child's task port and that part is skipped.
 */
#include <mach/mach.h>
#include <mach/mach_vm.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

static int failures;

static void check(const char *what, task_t task, mach_vm_address_t address, vm_purgable_t control, int state, kern_return_t want, int want_state)
{
	kern_return_t kr = mach_vm_purgable_control(task, address, control, &state);
	int ok = kr == want && (kr != KERN_SUCCESS || state == want_state);
	printf("%s: %s: kr %d state %d\n", ok ? "ok" : "FAIL", what, kr, state);
	failures += !ok;
}

static void check_child(mach_vm_size_t size)
{
	mach_vm_address_t a = 0;
	task_t task = TASK_NULL;
	pid_t child = fork();

	if (child == 0) {
		alarm(60);
		for (;;)
			pause();
	}
	if (child < 0 || task_for_pid(mach_task_self(), child, &task) != KERN_SUCCESS) {
		printf("skip: no task port for the child\n");
	} else if (mach_vm_allocate(task, &a, size, VM_FLAGS_ANYWHERE | VM_FLAGS_PURGABLE) != KERN_SUCCESS) {
		printf("FAIL: mach_vm_allocate in the child\n");
		failures++;
	} else {
		check("child: new memory is nonvolatile", task, a, VM_PURGABLE_GET_STATE, 0x55, KERN_SUCCESS, VM_PURGABLE_NONVOLATILE);
		check("child: setting volatile returns the old state", task, a, VM_PURGABLE_SET_STATE, VM_PURGABLE_VOLATILE, KERN_SUCCESS, VM_PURGABLE_NONVOLATILE);
		check("child: an unknown control is refused", task, a, 99, 0, KERN_INVALID_ARGUMENT, 0);
	}
	if (child > 0) {
		kill(child, SIGKILL);
		waitpid(child, NULL, 0);
	}
}

int main(void)
{
	mach_vm_size_t size = 4 * vm_page_size;
	mach_vm_address_t a = 0;
	int i, kept = 1;

	if (mach_vm_allocate(mach_task_self(), &a, size, VM_FLAGS_ANYWHERE | VM_FLAGS_PURGABLE) != KERN_SUCCESS) {
		printf("FAIL: mach_vm_allocate\n");
		return 1;
	}
	memset((void *)a, 0xAB, size);

	check("new memory is nonvolatile", mach_task_self(), a, VM_PURGABLE_GET_STATE, 0x55, KERN_SUCCESS, VM_PURGABLE_NONVOLATILE);
	check("an address inside the region", mach_task_self(), a + 5, VM_PURGABLE_GET_STATE, 0x55, KERN_SUCCESS, VM_PURGABLE_NONVOLATILE);
	check("setting volatile returns the old state", mach_task_self(), a, VM_PURGABLE_SET_STATE, VM_PURGABLE_VOLATILE, KERN_SUCCESS, VM_PURGABLE_NONVOLATILE);

	/* macOS says volatile here, or empty if it discarded the memory; Darling says nonvolatile */
	i = VM_PURGABLE_NONVOLATILE;
	if (mach_vm_purgable_control(mach_task_self(), a, VM_PURGABLE_SET_STATE, &i) != KERN_SUCCESS) {
		printf("FAIL: back to nonvolatile\n");
		failures++;
	}
	for (mach_vm_size_t n = 0; n < size; n++)
		kept &= ((unsigned char *)a)[n] == 0xAB;
	if (i != VM_PURGABLE_EMPTY && !kept) {
		printf("FAIL: the data is gone but the state was %d\n", i);
		failures++;
	}

	check("deny is refused", mach_task_self(), a, VM_PURGABLE_SET_STATE, VM_PURGABLE_DENY, KERN_INVALID_ARGUMENT, 0);
	check("an unknown control is refused", mach_task_self(), a, 99, 0, KERN_INVALID_ARGUMENT, 0);
	check("purge all", mach_task_self(), 0, VM_PURGABLE_PURGE_ALL, 0, KERN_SUCCESS, 0);

	mach_vm_deallocate(mach_task_self(), a, size);
	check_child(size);
	printf(failures ? "FAIL: vm-purgable\n" : "PASS: vm-purgable\n");
	return failures != 0;
}
