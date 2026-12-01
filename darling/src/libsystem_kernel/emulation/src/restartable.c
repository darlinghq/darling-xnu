/* XNU serves the restartable-range interface through MIG, backed by per-task state in the kernel.
 * Darling has no kernel task to interrupt, so the guest implementations validate the caller's ranges,
 * remember that a registration happened and keep the single-threaded semantics the objc runtime relies on. */

#include <mach/kern_return.h>
#include <mach/mach_init.h>
#include <mach/mach_port.h>
#include <mach/mach_types.h>
#include <mach/task.h>
#include <mach/vm_map.h>
#include <mach/message.h>
#include <mach/mig_errors.h>
#include <stdint.h>

/* xnu osfmk/kern/restartable.h defines this; no Darwin SDK header carries it. */
typedef struct {
	uint64_t location;
	unsigned short length;
	unsigned short recovery_offs;
	unsigned int flags;
} darling_restartable_range_t;

#define RESTARTABLE_OFFSET_MAX 4096u
/* Array bound of the MIG routine (osfmk/mach/restartable.defs); the client stub rejects longer arrays. */
#define RESTARTABLE_CALL_RANGE_MAX 64u

/* Only one registration is accepted per task, as on a release kernel. */
static int gRegistered;

static kern_return_t
callingTaskThreadCount(mach_msg_type_number_t *count)
{
	thread_act_array_t threads = NULL;
	mach_msg_type_number_t threadCount = 0;
	kern_return_t kr = task_threads(mach_task_self(), &threads, &threadCount);

	if (kr != KERN_SUCCESS)
		return kr;
	for (mach_msg_type_number_t i = 0; i < threadCount; i++)
		mach_port_deallocate(mach_task_self(), threads[i]);
	vm_deallocate(mach_task_self(), (vm_address_t)threads, threadCount * sizeof(thread_t));
	*count = threadCount;
	return KERN_SUCCESS;
}

/* Same rules as xnu's _ranges_validate: no wrap, offsets within a page, flags clear, and no
 * overlap. xnu detects overlap after sorting its MIG copy; a read-only pairwise scan gives the
 * same answers and leaves the caller's array untouched. */
static kern_return_t
validateRanges(const darling_restartable_range_t *ranges, uint32_t count)
{
	uint64_t end, recovery;

	for (uint32_t i = 0; i < count; i++) {
		if (ranges[i].length > RESTARTABLE_OFFSET_MAX
				|| ranges[i].recovery_offs > RESTARTABLE_OFFSET_MAX)
			return KERN_INVALID_ARGUMENT;
		if (ranges[i].flags)
			return KERN_INVALID_ARGUMENT;
		if (__builtin_add_overflow(ranges[i].location, (uint64_t)ranges[i].length, &end))
			return KERN_INVALID_ARGUMENT;
		if (__builtin_add_overflow(ranges[i].location, (uint64_t)ranges[i].recovery_offs, &recovery))
			return KERN_INVALID_ARGUMENT;
	}
	/* No addition below can wrap: every range passed the checks above. */
	for (uint32_t i = 0; i < count; i++) {
		for (uint32_t j = i + 1; j < count; j++) {
			if (ranges[i].location < ranges[j].location + ranges[j].length
					&& ranges[j].location < ranges[i].location + ranges[i].length)
				return KERN_INVALID_ARGUMENT;
		}
	}
	return KERN_SUCCESS;
}

__attribute__ ((visibility ("default")))
kern_return_t
task_restartable_ranges_register(task_t task, darling_restartable_range_t *ranges,
		mach_msg_type_number_t count)
{
	mach_msg_type_number_t threadCount;
	kern_return_t kr;

	/* The MIG client stub refuses an over-long array before it sends anything. */
	if (count > RESTARTABLE_CALL_RANGE_MAX)
		return MIG_ARRAY_TOO_LARGE;
	if (task == MACH_PORT_NULL)
		return MACH_SEND_INVALID_DEST;
	if (task != mach_task_self())
		return KERN_FAILURE;
	if (ranges == NULL || count == 0)
		return KERN_INVALID_ARGUMENT;

	kr = validateRanges(ranges, count);
	if (kr != KERN_SUCCESS)
		return kr;

	/* Registration is refused once done, and while the task has another thread. */
	if (gRegistered)
		return KERN_NOT_SUPPORTED;
	kr = callingTaskThreadCount(&threadCount);
	if (kr != KERN_SUCCESS)
		return KERN_FAILURE;
	if (threadCount != 1)
		return KERN_NOT_SUPPORTED;

	gRegistered = 1;
	return KERN_SUCCESS;
}

__attribute__ ((visibility ("default")))
kern_return_t
task_restartable_ranges_synchronize(task_t task)
{
	mach_msg_type_number_t threadCount;
	kern_return_t kr;

	if (task == MACH_PORT_NULL)
		return MACH_SEND_INVALID_DEST;
	if (task != mach_task_self())
		return KERN_FAILURE;

	/* xnu resets the PC of every other thread that is inside a registered range. Darling cannot do that,
	 * so with other threads present the call fails instead of reporting that they were restarted. */
	kr = callingTaskThreadCount(&threadCount);
	if (kr != KERN_SUCCESS || threadCount != 1)
		return KERN_FAILURE;
	return KERN_SUCCESS;
}
