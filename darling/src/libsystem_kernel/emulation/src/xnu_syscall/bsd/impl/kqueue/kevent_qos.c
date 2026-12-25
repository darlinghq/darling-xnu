#define __PTHREAD_EXPOSE_INTERNALS__ 1
#include <darling/emulation/xnu_syscall/bsd/impl/kqueue/kevent_qos.h>

#include <stdbool.h>
#include <stddef.h>
#include <sys/errno.h>
#include <sys/fcntl.h>
#include <sys/mman.h>

#if !defined(VARIANT_DYLD) && !defined(__ppc__)
#include <pthread.h>
#include <libsimple/lock.h>
#include <pthread/priority_private.h>
#include <pthread/workqueue_syscalls.h>
#endif

#include <darling/emulation/common/base.h>
#include <darling/emulation/conversion/errno.h>
#include <darling/emulation/common/simple.h>
#include <darling/emulation/xnu_syscall/bsd/impl/fcntl/fcntl.h>
#include <darling/emulation/linux_premigration/linux-syscalls/linux.h>
#include <darling/emulation/xnu_syscall/bsd/impl/kqueue/kqueue.h>
#include <darling/emulation/xnu_syscall/bsd/impl/bsdthread/workq_kernreturn.h>
#include <darling/emulation/xnu_syscall/bsd/impl/kqueue/kevent64.h>
#include <darling/emulation/xnu_syscall/bsd/impl/mman/mman.h>
#include <darling/emulation/xnu_syscall/bsd/impl/unistd/close.h>

static int default_kq = -1;

extern void* memmove(void* dst, const void* src, __SIZE_TYPE__ n);

static void kevent_qos_to_64(const struct kevent_qos_s *ev, struct kevent64_s* ev64);
static void kevent_64_to_qos(const struct kevent64_s* ev64, struct kevent_qos_s *ev);

#define KEVENT_STACK_BATCH 16

#if !defined(VARIANT_DYLD) && !defined(__ppc__)
static libsimple_lock_t workq_event_lock = LIBSIMPLE_LOCK_INITIALIZER;
static bool workq_event_manager_running;

struct workq_receive_area {
	_Alignas(uint64_t) unsigned char storage[WQ_KEVENT_DATA_SIZE];
};

struct legacy_workq_event {
	struct wq_kevent_data delivery;
	struct workq_receive_area area;
	bool child;
};

static void complete_legacy_workq_event(struct wq_kevent_data* delivery)
{
	struct legacy_workq_event* event = (void*)delivery;
	if (event->child)
		sys_munmap(event, sizeof(*event));
	else
		sem_up(&delivery->sem);
}

// The manager can scan once while every worker still owns a different area.
static struct workq_receive_area workq_receive_areas[WQ_MAX_THREADS + 1];
static unsigned int workq_receive_refs[WQ_MAX_THREADS + 1];

// Keep at most one outstanding batch per worker the workqueue can run.
struct workq_event_batch {
	struct wq_kevent_data delivery;
	struct kevent_qos_s events[KEVENT_STACK_BATCH];
	struct workq_receive_area* area;
	int kq;
	bool synchronous;
};

static struct workq_event_batch workq_event_batches[WQ_MAX_THREADS];
static bool workq_event_batch_used[WQ_MAX_THREADS];
static int workq_event_batch_space = WQ_MAX_THREADS;

extern void sigexc_setup2(void);

static int workq_event_priority(int qos)
{
	return qos ? qos : _pthread_default_priority(0);
}

static void apply_workq_changes(int kq, struct kevent_qos_s* events, int count)
{
	if (kq < 0 || count == 0)
		return;
	struct kevent64_s changes[KEVENT_STACK_BATCH], errors[KEVENT_STACK_BATCH];
	for (int i = 0; i < count; ++i)
		kevent_qos_to_64(&events[i], &changes[i]);
	// Without room for errors, kevent stops at the first change that fails (a
	// stale entry, say) and drops the ones after it.
	sys_kevent64_qos(kq, changes, count, errors, count,
		KEVENT_FLAG_ERROR_EVENTS, NULL, events, NULL);
}

static struct workq_receive_area* reserve_workq_receive_area(void)
{
	struct workq_receive_area* area = NULL;
	libsimple_lock_lock(&workq_event_lock);
	for (size_t i = 0; i < WQ_MAX_THREADS + 1; ++i) {
		if (workq_receive_refs[i] == 0) {
			workq_receive_refs[i] = 1;
			area = &workq_receive_areas[i];
			break;
		}
	}
	libsimple_lock_unlock(&workq_event_lock);
	return area;
}

static void release_workq_receive_area(struct workq_receive_area* area)
{
	libsimple_lock_lock(&workq_event_lock);
	--workq_receive_refs[area - workq_receive_areas];
	libsimple_lock_unlock(&workq_event_lock);
}

static void release_workq_event_batch(struct workq_event_batch* batch)
{
	libsimple_lock_lock(&workq_event_lock);
	--workq_receive_refs[batch->area - workq_receive_areas];
	workq_event_batch_used[batch - workq_event_batches] = false;
	libsimple_lock_unlock(&workq_event_lock);
	sem_up(&workq_event_batch_space);
}

static void complete_workq_event_batch(struct wq_kevent_data* delivery)
{
	struct workq_event_batch* batch = (struct workq_event_batch*)
		((char*)delivery - offsetof(struct workq_event_batch, delivery));
	if (batch->synchronous) {
		sem_up(&delivery->sem);
		return;
	}
	apply_workq_changes(batch->kq, batch->events, delivery->nevents);
	release_workq_event_batch(batch);
}

static struct workq_event_batch* reserve_workq_event_batch(struct workq_receive_area* area)
{
	sem_down(&workq_event_batch_space, -1);
	struct workq_event_batch* batch = NULL;
	libsimple_lock_lock(&workq_event_lock);
	for (size_t i = 0; i < WQ_MAX_THREADS; ++i) {
		if (!workq_event_batch_used[i]) {
			batch = &workq_event_batches[i];
			workq_event_batch_used[i] = true;
			batch->area = area;
			++workq_receive_refs[area - workq_receive_areas];
			break;
		}
	}
	libsimple_lock_unlock(&workq_event_lock);
	if (!batch)
		sem_up(&workq_event_batch_space);
	return batch;
}

static bool workq_events_may_overlap(const struct kevent_qos_s* events, int count, int priority)
{
	if (priority & _PTHREAD_PRIORITY_EVENT_MANAGER_FLAG)
		return false;
	for (int i = 0; i < count; ++i) {
		// A level-triggered note can remain readable until the callback acts on it.
		if (!(events[i].flags & (EV_CLEAR | EV_DISPATCH | EV_ONESHOT)))
			return false;
	}
	return true;
}

static int deliver_workq_events(int kq, const struct kevent_qos_s *pending, int count,
	int priority, struct workq_receive_area* area)
{
	struct workq_event_batch* batch = reserve_workq_event_batch(area);
	if (!batch)
		return -ENOMEM;

	batch->kq = kq;
	batch->synchronous = !workq_events_may_overlap(pending, count, priority);
	memmove(batch->events, pending, (size_t)count * sizeof(*pending));
	batch->delivery = (struct wq_kevent_data) {
		.events = batch->events,
		.nevents = count,
		.capacity = KEVENT_STACK_BATCH,
		.completed = complete_workq_event_batch,
	};
	const bool synchronous = batch->synchronous;
	int status = sys_workq_kernreturn(WQOPS_QUEUE_REQTHREAD_FOR_KEVENT, &batch->delivery, 1, priority);
	if (status < 0) {
		release_workq_event_batch(batch);
	} else if (synchronous) {
		sem_down(&batch->delivery.sem, -1);
		apply_workq_changes(kq, batch->events, batch->delivery.nevents);
		release_workq_event_batch(batch);
	}
	return status;
}

static void* workq_event_manager(void* argument)
{
	int kq = (int)(intptr_t) argument;
	struct kevent64_s ready[KEVENT_STACK_BATCH];
	struct kevent_qos_s events[KEVENT_STACK_BATCH];

	// pthread_create can inherit the emulated syscall's signal mask.
	sigexc_setup2();
	for (;;) {
		struct workq_receive_area* area = reserve_workq_receive_area();
		if (!area)
			break;
		unsigned long available = sizeof(area->storage);
		int count = sys_kevent64_qos_data(kq, NULL, 0, ready, KEVENT_STACK_BATCH,
			KEVENT_FLAG_STACK_DATA, NULL, NULL, events, area->storage, &available);
		if (count <= 0) {
			release_workq_receive_area(area);
			if (count < 0 && count != -EINTR)
				break;
			continue;
		}

		for (int i = 0; i < count; ++i)
			kevent_64_to_qos(&ready[i], &events[i]);
		// One upcall has one priority. In particular, libdispatch drains
		// anonymous timers only on event-manager deliveries.
		for (int begin = 0; begin < count;) {
			int priority = workq_event_priority(events[begin].qos);
			int end = begin + 1;
			while (end < count && workq_event_priority(events[end].qos) == priority)
				++end;
			if (deliver_workq_events(kq, events + begin, end - begin, priority, area) < 0) {
				release_workq_receive_area(area);
				goto out;
			}
			begin = end;
		}
		release_workq_receive_area(area);
	}

out:
	libsimple_lock_lock(&workq_event_lock);
	workq_event_manager_running = false;
	libsimple_lock_unlock(&workq_event_lock);
	return NULL;
}

void workq_event_postfork_child(struct wq_kevent_data* current_delivery)
{
	libsimple_lock_init(&workq_event_lock);
	workq_event_manager_running = false;
	__atomic_store_n(&default_kq, -1, __ATOMIC_RELAXED);
	workq_event_batch_space = WQ_MAX_THREADS;
	for (size_t i = 0; i < WQ_MAX_THREADS; ++i)
		workq_event_batch_used[i] = false;
	for (size_t i = 0; i < WQ_MAX_THREADS + 1; ++i)
		workq_receive_refs[i] = 0;
	if (current_delivery && current_delivery->completed == complete_workq_event_batch) {
		struct workq_event_batch* batch = (struct workq_event_batch*)
			((char*)current_delivery - offsetof(struct workq_event_batch, delivery));
		// The forking worker still returns its own batch in the child.
		// Its changelist belongs to the parent's default kqueue.
		workq_event_batch_used[batch - workq_event_batches] = true;
		workq_receive_refs[batch->area - workq_receive_areas] = 1;
		batch->kq = -1;
		batch->synchronous = false;
		--workq_event_batch_space;
	} else if (current_delivery && current_delivery->completed == complete_legacy_workq_event) {
		struct legacy_workq_event* event = (void*)current_delivery;
		event->child = true;
	}
}

static int start_workq_event_manager(int kq)
{
	pthread_attr_t attr;
	pthread_t thread;
	int error = 0;

	libsimple_lock_lock(&workq_event_lock);
	if (workq_event_manager_running)
		goto out;
	error = pthread_attr_init(&attr);
	if (error != 0)
		goto out;
	error = pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
	if (error == 0)
		error = pthread_create(&thread, &attr, workq_event_manager, (void*)(intptr_t) kq);
	pthread_attr_destroy(&attr);
	if (error == 0)
		workq_event_manager_running = true;
out:
	libsimple_lock_unlock(&workq_event_lock);
	return error;
}
#endif

// Batches too large for the stack are mapped directly, as libsystem_kernel
// sits below the malloc implementation. Returns NULL on failure.
static struct kevent64_s* kevent_buffer_map(int count, unsigned long* size)
{
	void* buffer;

	if ((unsigned long) count > ~0ul / sizeof(struct kevent64_s))
		return NULL;

	*size = (unsigned long) count * sizeof(struct kevent64_s);
	buffer = sys_mmap(NULL, *size, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE, -1, 0);
	if ((unsigned long) buffer > -4096ul)
		return NULL;

	return buffer;
}

static void kevent_buffer_unmap(struct kevent64_s* buffer, unsigned long size)
{
	if (buffer != NULL)
		sys_munmap(buffer, size);
}

long sys_kevent_qos(int	kq, const struct kevent_qos_s *changelist, int nchanges,
			struct	kevent_qos_s *eventlist, int nevents,
			void* data_out, unsigned long* data_available, unsigned int flags)
{
	int rv;
	struct kevent64_s* changelist64 = NULL;
	struct kevent64_s* eventlist64 = NULL;
	struct wq_kevent_data wq_kevent;
	struct wq_kevent_data* delivery = &wq_kevent;
	void (*complete)(struct wq_kevent_data*) = NULL;
#if !defined(VARIANT_DYLD) && !defined(__ppc__)
	struct legacy_workq_event* legacy = NULL;
	unsigned long legacy_available;
#endif
	struct timespec polling_timeout = {};
	struct kevent64_s small_changes[KEVENT_STACK_BATCH], small_events[KEVENT_STACK_BATCH];
	struct kevent_qos_s workq_event;
	struct kevent64_s* mapped_changes = NULL;
	struct kevent64_s* mapped_events = NULL;
	unsigned long mapped_changes_size = 0, mapped_events_size = 0;
	bool workq = (flags & KEVENT_FLAG_WORKQ) != 0;
	bool error_events = (flags & KEVENT_FLAG_ERROR_EVENTS) != 0;

	if (nchanges < 0 || nevents < 0)
		return -EINVAL;

	if ((kq == -1) != workq)
		return -EINVAL;

	if (workq && __atomic_load_n(&default_kq, __ATOMIC_ACQUIRE) == -1)
	{
		int expected = -1;
		int new_kq = sys_kqueue();

		if (new_kq < 0)
			return new_kq;
		sys_fcntl_nocancel(new_kq, F_SETFD, FD_CLOEXEC);
		// Threads racing here must all end up on the same kqueue
		if (!__atomic_compare_exchange_n(&default_kq, &expected, new_kq, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE))
			sys_close_nocancel(new_kq);
	}

	if (workq)
		kq = __atomic_load_n(&default_kq, __ATOMIC_ACQUIRE);

#if !defined(VARIANT_DYLD) && !defined(__ppc__)
	// Darwin's error-only submissions register events for independent workq
	// delivery. Starting the waiter before applying the first changelist
	// leaves the queue ready even if registration itself reports an error.
	if (workq && error_events) {
		int error = start_workq_event_manager(kq);
		if (error != 0)
			return -error;
	}
#endif

	// Counts come from the caller: keep small batches on the stack, map larger ones
	if (changelist != NULL && nchanges > 0)
	{
		int i;

		if (nchanges <= KEVENT_STACK_BATCH)
			changelist64 = small_changes;
		else
		{
			mapped_changes = kevent_buffer_map(nchanges, &mapped_changes_size);
			if (mapped_changes == NULL)
				return -ENOMEM;
			changelist64 = mapped_changes;
		}
		for (i = 0; i < nchanges; i++)
			kevent_qos_to_64(&changelist[i], &changelist64[i]);
	}
	if (eventlist != NULL && nevents > 0)
	{
		if (nevents <= KEVENT_STACK_BATCH)
			eventlist64 = small_events;
		else
		{
			mapped_events = kevent_buffer_map(nevents, &mapped_events_size);
			if (mapped_events == NULL)
			{
				kevent_buffer_unmap(mapped_changes, mapped_changes_size);
				return -ENOMEM;
			}
			eventlist64 = mapped_events;
		}
	}
	if (nevents == 0 && workq && !error_events)
	{
		eventlist = &workq_event;
		nevents = 1;
		eventlist64 = small_events;
	}

#if !defined(VARIANT_DYLD) && !defined(__ppc__)
	// The implicit delivery has no user event list to retain receive data.
	if (eventlist == &workq_event && (!data_out || !data_available)) {
		legacy = sys_mmap(NULL, sizeof(*legacy), PROT_READ | PROT_WRITE,
			MAP_PRIVATE | MAP_ANON, -1, 0);
		if ((uintptr_t)legacy >= (uintptr_t)-4095) {
			rv = (int)(intptr_t)legacy;
			legacy = NULL;
			goto out;
		}
		delivery = &legacy->delivery;
		complete = complete_legacy_workq_event;
		data_out = legacy->area.storage;
		legacy_available = sizeof(legacy->area.storage);
		data_available = &legacy_available;
		flags |= KEVENT_FLAG_STACK_DATA;
	}
#endif

	rv = sys_kevent64_qos_data(kq, changelist64, nchanges, eventlist64, nevents, flags,
		(flags & KEVENT_FLAG_IMMEDIATE) ? &polling_timeout : NULL, changelist, eventlist,
		data_out, data_available);

	if (rv > 0)
	{
		int i;

		for (i = 0; i < rv; i++)
			kevent_64_to_qos(&eventlist64[i], &eventlist[i]);
	}

	if (workq && !error_events && rv > 0)
	{
		// Pass to workqueue and wait
		*delivery = (struct wq_kevent_data) {
			.events = eventlist,
			.nevents = rv,
			.capacity = nevents,
			.completed = complete,
		};

		int request = sys_workq_kernreturn(WQOPS_QUEUE_REQTHREAD_FOR_KEVENT, delivery, 1, 0);
		if (request < 0) {
			rv = request;
			goto out;
		}
		sem_down(&delivery->sem, -1);

		rv = delivery->nevents;
		if (rv > 0)
			memmove(eventlist, delivery->events, (size_t)rv * sizeof(struct kevent_qos_s));
	}

out:
#if !defined(VARIANT_DYLD) && !defined(__ppc__)
	if (legacy != NULL)
		sys_munmap(legacy, sizeof(*legacy));
#endif
	kevent_buffer_unmap(mapped_events, mapped_events_size);
	kevent_buffer_unmap(mapped_changes, mapped_changes_size);
	return rv;
}


void kevent_qos_to_64(const struct kevent_qos_s *ev, struct kevent64_s* ev64)
{
	ev64->ident = ev->ident;
	ev64->filter = ev->filter;
	ev64->flags = ev->flags;
	ev64->fflags = ev->fflags;
	ev64->data = ev->data;
	ev64->udata = ev->udata;
	ev64->ext[0] = ev->ext[0];
	ev64->ext[1] = ev->ext[1];
}

void kevent_64_to_qos(const struct kevent64_s* ev64, struct kevent_qos_s *ev)
{
	ev->ident = ev64->ident;
	ev->filter = ev64->filter;
	ev->flags = ev64->flags;
	ev->xflags = 0;
	ev->fflags = ev64->fflags;
	ev->data = ev64->data;
	ev->udata = ev64->udata;
	ev->ext[0] = ev64->ext[0];
	ev->ext[1] = ev64->ext[1];
	// The copyout backend supplies the Mach message QoS and auxiliary size in ext[2] and ext[3].
}
