// mach_vm_map() into another task. The in-process fast path (_kernelrpc_mach_vm_map_trap) only maps into the calling
// task; for any other task it must answer MACH_SEND_INVALID_DEST, on which libsyscall sends the request to the task's
// port instead, as XNU's trap does. An answer of KERN_FAILURE from the fast path ends the call without the message.
//
// A child process is made, its task port is taken with task_for_pid(), and memory is mapped into it with
// mach_vm_map() (anonymous, maximum protection VM_PROT_ALL, default inheritance: the arguments that select the fast
// path) and with vm_map(), which always sends the message and so is the control. The memory must exist in the child:
// it is written and read back through the task port.
#include <errno.h>
#include <mach/mach.h>
#include <mach/mach_vm.h>
#include <mach/vm_map.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

static int failures;
#define CHECK(cond, ...) do { if (!(cond)) { failures++; printf("FAIL: " __VA_ARGS__); printf("\n"); } } while (0)

static void check_memory(task_t task, mach_vm_address_t address, mach_vm_size_t size, const char *what)
{
	char pattern[64];
	memset(pattern, 0x5a, sizeof(pattern));
	kern_return_t kr = mach_vm_write(task, address, (vm_offset_t)pattern, sizeof(pattern));
	CHECK(kr == KERN_SUCCESS, "%s: mach_vm_write: kr=%d", what, kr);
	char back[64];
	memset(back, 0, sizeof(back));
	mach_vm_size_t out = 0;
	kr = mach_vm_read_overwrite(task, address, sizeof(back), (mach_vm_address_t)back, &out);
	CHECK(kr == KERN_SUCCESS && out == sizeof(back) && memcmp(back, pattern, sizeof(back)) == 0,
	      "%s: read back: kr=%d size=%llu", what, kr, (unsigned long long)out);
	kr = mach_vm_deallocate(task, address, size);
	CHECK(kr == KERN_SUCCESS, "%s: mach_vm_deallocate: kr=%d", what, kr);
}

int main(void)
{
	setvbuf(stdout, NULL, _IOLBF, 0);

	pid_t child = fork();
	if (child == 0) {
		for (;;)
			pause();
	}
	if (child < 0) {
		printf("FAIL: fork: %d\n", errno);
		return 1;
	}

	task_t task = MACH_PORT_NULL;
	kern_return_t kr = task_for_pid(mach_task_self(), child, &task);
	if (kr != KERN_SUCCESS) {
		printf("SKIP: task_for_pid(child): kr=%d (needs a privileged caller)\n", kr);
		kill(child, SIGKILL);
		waitpid(child, NULL, 0);
		return 0;
	}

	const mach_vm_size_t size = 4 * vm_page_size;

	mach_vm_address_t address = 0;
	kr = mach_vm_map(task, &address, size, 0, VM_FLAGS_ANYWHERE, MACH_PORT_NULL, 0, FALSE,
	                 VM_PROT_READ | VM_PROT_WRITE, VM_PROT_ALL, VM_INHERIT_DEFAULT);
	CHECK(kr == KERN_SUCCESS, "mach_vm_map into another task: kr=%d", kr);
	CHECK(kr != KERN_SUCCESS || address != 0, "mach_vm_map into another task: no address");
	if (kr == KERN_SUCCESS && address != 0)
		check_memory(task, address, size, "mach_vm_map");

	vm_address_t legacy = 0;
	kr = vm_map(task, &legacy, (vm_size_t)size, 0, VM_FLAGS_ANYWHERE, MACH_PORT_NULL, 0, FALSE,
	            VM_PROT_READ | VM_PROT_WRITE, VM_PROT_ALL, VM_INHERIT_DEFAULT);
	CHECK(kr == KERN_SUCCESS, "vm_map into another task: kr=%d", kr);
	CHECK(kr != KERN_SUCCESS || legacy != 0, "vm_map into another task: no address");
	if (kr == KERN_SUCCESS && legacy != 0)
		check_memory(task, legacy, size, "vm_map");

	// the calling task still takes the fast path
	mach_vm_address_t own = 0;
	kr = mach_vm_map(mach_task_self(), &own, size, 0, VM_FLAGS_ANYWHERE, MACH_PORT_NULL, 0, FALSE,
	                 VM_PROT_READ | VM_PROT_WRITE, VM_PROT_ALL, VM_INHERIT_DEFAULT);
	CHECK(kr == KERN_SUCCESS && own != 0, "mach_vm_map into the calling task: kr=%d", kr);
	if (kr == KERN_SUCCESS && own != 0) {
		memset((void *)own, 0x11, (size_t)size);
		CHECK(mach_vm_deallocate(mach_task_self(), own, size) == KERN_SUCCESS, "mach_vm_deallocate of the own mapping");
	}

	kill(child, SIGKILL);
	waitpid(child, NULL, 0);
	if (failures == 0)
		printf("PASS: mach_vm_map and vm_map into another task\n");
	return failures != 0;
}
