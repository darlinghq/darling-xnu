/*
 * Copyright (C) 2026 Lubos Dolezel
 */

#define __PTHREAD_EXPOSE_INTERNALS__ 1
#include <darling/emulation/xnu_syscall/bsd/impl/kqueue/kevent_qos.h>
#include <darling/emulation/xnu_syscall/bsd/impl/kqueue/kevent_id.h>
#include <sys/errno.h>

#if !defined(VARIANT_DYLD) && !defined(__ppc__)

#include <stdbool.h>
#include <stddef.h>
#include <pthread.h>
#include <sys/mman.h>
#include <sys/queue.h>
#include <sys/uio.h>
#include <libsimple/lock.h>

#include <pthread/priority_private.h>
#include <pthread/workqueue_private.h>
#include <pthread/workqueue_syscalls.h>
#include <darling/emulation/common/base.h>
#include <darling/emulation/common/tsd.h>
#include <darling/emulation/conversion/errno.h>
#include <darling/emulation/conversion/fcntl/open.h>
#include <darling/emulation/linux_premigration/ext/futex.h>
#include <darling/emulation/linux_premigration/ext/sys/epoll.h>
#include <darling/emulation/linux_premigration/ext/sys/eventfd.h>
#include <darling/emulation/linux_premigration/linux-syscalls/linux.h>
#include <darling/emulation/xnu_syscall/bsd/impl/bsdthread/workq_kernreturn.h>
#include <darling/emulation/xnu_syscall/bsd/impl/kqueue/kqueue.h>
#include <darling/emulation/xnu_syscall/bsd/impl/mman/mman.h>

struct workloop_batch {
	uint64_t id;
	struct kevent_qos_s events[WORKQ_KEVENT_EVENT_BUFFER_LEN];
	_Alignas(uint64_t) unsigned char data[WQ_KEVENT_DATA_SIZE];
};

// libpthread reads the workloop ID immediately before the first event.
_Static_assert(offsetof(struct workloop_batch, events) == sizeof(uint64_t), "workloop upcall layout");

struct workloop_waiter {
	LIST_ENTRY(workloop_waiter) entry;
	uint64_t id;
	bool woken;
	int* blocked;
	int blocked_tid;
};

struct workloop {
	LIST_ENTRY(workloop) entry;
	LIST_HEAD(, workloop_waiter) waiters;
	struct kevent_qos_s request;
	struct workloop_batch batch;
	struct wq_kevent_data delivery;
	// A readiness result can outlive its kqueue or workloop ID.
	uint64_t watch;
	int kq;
	uint32_t owner;
	unsigned int blocked_count;
	bool registered;
	bool pending;
	bool inflight;
	bool detached;
	bool readable;
	bool armed;
	// kqueue_workloop_ctl(KQ_WORKLOOP_CREATE) holds the workloop until KQ_WORKLOOP_DESTROY.
	bool created;
};

static LIST_HEAD(workloop_list, workloop) workloops = LIST_HEAD_INITIALIZER(workloops);
static libsimple_lock_t workloop_lock = LIBSIMPLE_LOCK_INITIALIZER;
static int workloop_pollfd = -1;
static int workloop_notifyfd = -1;
static uint64_t next_watch;

static void workloop_complete(struct wq_kevent_data* delivery);
static void* workloop_poll(void* arg);
extern void sigexc_setup2(void);
extern int kqueue_close(int fd);
extern bool kqueue_has_notes(int fd) __attribute__((weak_import));
extern bool kqueue_set_close_notify(int fd, int eventfd) __attribute__((weak_import));

static struct workloop* workloop_find_locked(uint64_t id)
{
	struct workloop* loop;
	LIST_FOREACH(loop, &workloops, entry) {
		if (loop->batch.id == id)
			return loop;
	}
	return NULL;
}

static struct workloop* workloop_create_locked(uint64_t id)
{
	struct workloop* loop = sys_mmap(NULL, sizeof(*loop), PROT_READ | PROT_WRITE,
		MAP_PRIVATE | MAP_ANON, -1, 0);
	if ((uintptr_t)loop >= (uintptr_t)-4095)
		return NULL;

	loop->batch.id = id;
	loop->kq = -1;
	LIST_INSERT_HEAD(&workloops, loop, entry);
	return loop;
}

static void workloop_remove_idle_locked(struct workloop* loop)
{
	if (loop->kq >= 0 && !loop->inflight && !kqueue_has_notes(loop->kq)) {
		kqueue_close(loop->kq);
		loop->kq = -1;
		loop->watch = 0;
		loop->armed = false;
		loop->readable = false;
	}
	if (!loop->registered && !loop->created && !loop->inflight && !loop->owner &&
			!loop->blocked_count && loop->kq < 0 && LIST_EMPTY(&loop->waiters)) {
		LIST_REMOVE(loop, entry);
		sys_munmap(loop, sizeof(*loop));
	}
}

static int workloop_watch_locked(struct workloop* loop, int operation)
{
	// Leave readiness disarmed while a worker owns the delivery. As soon
	// as it returns, we can apply its changes before enabling another upcall.
	struct epoll_event event = {
		.events = EPOLLIN | EPOLLONESHOT,
		.data.u64 = loop->watch,
	};
	long result = LINUX_SYSCALL(__NR_epoll_ctl, workloop_pollfd, operation, loop->kq, &event);
	loop->armed = result == 0;
	return result < 0 ? -errno_linux_to_bsd(result) : 0;
}

static int workloop_collect_locked(struct workloop* loop, struct kevent_qos_s* events,
	int capacity, bool scan, void* data_out, unsigned long* data_available, unsigned int flags)
{
	int count = 0;
	if (loop->pending) {
		events[0] = loop->request;
		events[0].flags |= EV_CLEAR;
		events[0].data = 0;
		loop->pending = false;
		count = 1;
	}
	if (loop->kq >= 0 && count < capacity && (scan || loop->readable)) {
		loop->readable = false;
		int ready = sys_kevent_qos(loop->kq, NULL, 0, events + count, capacity - count,
			data_out, data_available, KEVENT_FLAG_IMMEDIATE | (flags & KEVENT_FLAG_STACK_DATA));
		if (ready < 0)
			return count ? count : ready;
		count += ready;
	}
	return count;
}

static int workloop_prepare_locked(struct workloop* loop)
{
	if (loop->inflight || loop->owner)
		return 0;

	unsigned long available = sizeof(loop->batch.data);
	int count = workloop_collect_locked(loop, loop->batch.events,
		WORKQ_KEVENT_EVENT_BUFFER_LEN, false, loop->batch.data, &available, KEVENT_FLAG_STACK_DATA);
	if (count <= 0) {
		if (loop->kq >= 0 && !loop->armed)
			workloop_watch_locked(loop, EPOLL_CTL_MOD);
		return 0;
	}

	int priority = loop->batch.events[0].qos;
	for (int i = 1; i < count; ++i) {
		int candidate = loop->batch.events[i].qos;
		if (_pthread_priority_thread_qos(candidate) > _pthread_priority_thread_qos(priority))
			priority = candidate;
	}
	loop->delivery = (struct wq_kevent_data) {
		.events = loop->batch.events,
		.nevents = count,
		.capacity = WORKQ_KEVENT_EVENT_BUFFER_LEN,
		.completed = workloop_complete,
	};
	loop->inflight = true;
	return priority ? priority : _pthread_default_priority(0);
}

static void* workloop_poll(void* arg)
{
	int pollfd = (int)(intptr_t)arg;
	sigexc_setup2();
	for (;;) {
		struct epoll_event event;
		int result = epoll_wait(pollfd, &event, 1, -1);
		if (result < 0 && errno == EINTR)
			continue;
		if (result < 0)
			break;
		if (!result)
			continue;
		libsimple_lock_lock(&workloop_lock);
		if (!event.data.u64) {
			eventfd_t discarded;
			eventfd_read(workloop_notifyfd, &discarded);
			struct workloop* loop;
			struct workloop* next;
			LIST_FOREACH_SAFE(loop, &workloops, entry, next)
				workloop_remove_idle_locked(loop);
			libsimple_lock_unlock(&workloop_lock);
			continue;
		}

		struct workloop* loop;
		int priority = 0;
		LIST_FOREACH(loop, &workloops, entry) {
			if (loop->watch != event.data.u64)
				continue;
			loop->armed = false;
			loop->readable = true;
			priority = workloop_prepare_locked(loop);
			workloop_remove_idle_locked(loop);
			break;
		}
		libsimple_lock_unlock(&workloop_lock);
		if (priority)
			workq_enqueue_workloop(&loop->delivery, priority);
	}
	return NULL;
}

static int workloop_open_queue_locked(struct workloop* loop)
{
	if (!kqueue_has_notes || !kqueue_set_close_notify)
		return ENOSYS;
	if (workloop_pollfd < 0) {
		long fd = LINUX_SYSCALL(__NR_epoll_create1, LINUX_O_CLOEXEC);
		if (fd < 0)
			return -errno_linux_to_bsd(fd);

		long notify = LINUX_SYSCALL(__NR_eventfd2, 0, EFD_CLOEXEC | EFD_NONBLOCK);
		if (notify < 0) {
			LINUX_SYSCALL1(__NR_close, fd);
			return -errno_linux_to_bsd(notify);
		}
		// Watch token zero is reserved for invalidation after implicit deletion.
		struct epoll_event event = { .events = EPOLLIN, .data.u64 = 0 };
		long status = LINUX_SYSCALL(__NR_epoll_ctl, fd, EPOLL_CTL_ADD, notify, &event);
		pthread_attr_t attr;
		pthread_t thread;
		int error = status < 0 ? -errno_linux_to_bsd(status) : pthread_attr_init(&attr);
		if (!error) {
			error = pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
			workloop_notifyfd = (int)notify;
			if (!error)
				error = pthread_create(&thread, &attr, workloop_poll, (void*)(intptr_t)fd);
			pthread_attr_destroy(&attr);
		}
		if (error) {
			workloop_notifyfd = -1;
			LINUX_SYSCALL1(__NR_close, notify);
			LINUX_SYSCALL1(__NR_close, fd);
			return error;
		}
		workloop_pollfd = (int)fd;
	}

	int kq = sys_kqueue();
	if (kq < 0)
		return -kq;
	if (!kqueue_set_close_notify(kq, workloop_notifyfd)) {
		kqueue_close(kq);
		return EBADF;
	}
	loop->kq = kq;
	loop->watch = ++next_watch;
	int error = workloop_watch_locked(loop, EPOLL_CTL_ADD);
	if (error) {
		kqueue_close(kq);
		loop->kq = -1;
		loop->watch = 0;
	}
	return error;
}

static int workloop_debounce(struct workloop* loop, struct kevent_qos_s* change)
{
	uint64_t address = change->ext[EV_EXTIDX_WL_ADDR];
	uint64_t value = 0;
	int error = 0;

	if (address) {
		if (address > UINTPTR_MAX || address % sizeof(value))
			return EINVAL;
		struct iovec local = { &value, sizeof(value) };
		struct iovec remote = { (void*)(uintptr_t)address, sizeof(value) };
		if (LINUX_SYSCALL(__NR_process_vm_readv, LINUX_SYSCALL0(__NR_getpid),
				&local, 1, &remote, 1, 0) != sizeof(value))
			return EFAULT;

		if ((value ^ change->ext[EV_EXTIDX_WL_VALUE]) & change->ext[EV_EXTIDX_WL_MASK])
			error = ESTALE;
		change->ext[EV_EXTIDX_WL_VALUE] = value;
		if (!error && (change->fflags & NOTE_WL_DISCOVER_OWNER))
			loop->owner = (uint32_t)value & ~3u;
	}

	uint32_t self = (uint32_t)(uintptr_t)_pthread_getspecific_direct(_PTHREAD_TSD_SLOT_MACH_THREAD_SELF);
	if ((change->fflags & NOTE_WL_END_OWNERSHIP) && loop->owner == (self & ~3u))
		loop->owner = 0;

	return error;
}

// NOTE_WL_SYNC_IPC hands the priority of a thread that waits for the reply of a mach message to the workloop that
// serves the port, so that the workloop is not starved. The change is checked like the kernel checks it, but
// there are no turnstiles to push on, so the hint never takes hold: that is what the kernel reports as ENOENT
// when the port has no inheritance chain to extend, and callers (libdispatch's IPC handoff) take it as "nothing to
// do". Dropping or touching a hint that never took hold reports ENOENT as well.
static int workloop_change_sync_ipc_locked(struct workloop* loop, struct kevent_qos_s* change)
{
	if ((change->flags & (EV_ENABLE | EV_DELETE)) == EV_ENABLE)
		return EINVAL;
	if (!(change->flags & EV_ADD) || (change->flags & EV_DELETE))
		return ENOENT;
	if (!(change->flags & EV_DISABLE) ||
			(change->fflags & (NOTE_WL_UPDATE_QOS | NOTE_WL_DISCOVER_OWNER)))
		return EINVAL;

	int error = workloop_debounce(loop, change);
	if (error == ESTALE && (change->fflags & NOTE_WL_IGNORE_ESTALE))
		return 0;
	return error ? error : ENOENT;
}

static int workloop_change_request_locked(struct workloop* loop, struct kevent_qos_s* change)
{
	if (change->ident != loop->batch.id)
		return EINVAL;
	if ((change->flags & EV_DELETE) &&
			(change->fflags & (NOTE_WL_UPDATE_QOS | NOTE_WL_DISCOVER_OWNER)))
		return EINVAL;
	if (!loop->registered && (!(change->flags & EV_ADD) || (change->flags & EV_DELETE)))
		return ENOENT;

	bool set_priority = !loop->registered || (change->fflags & NOTE_WL_UPDATE_QOS);
	if (set_priority && !_pthread_priority_thread_qos(change->qos))
		return ERANGE;

	int error = workloop_debounce(loop, change);
	if (error == ESTALE && (change->fflags & NOTE_WL_IGNORE_ESTALE))
		return 0;
	if (error)
		return error;

	if (change->flags & EV_DELETE) {
		loop->registered = false;
		loop->pending = false;
		return 0;
	}

	int priority = loop->request.qos;
	loop->request = *change;
	if (!set_priority)
		loop->request.qos = priority;
	loop->registered = true;
	loop->pending = !(change->flags & EV_DISABLE);
	return 0;
}

static struct workloop_waiter* workloop_find_waiter_locked(struct workloop* loop, uint64_t id)
{
	struct workloop_waiter* waiter;
	LIST_FOREACH(waiter, &loop->waiters, entry) {
		if (waiter->id == id)
			return waiter;
	}
	return NULL;
}

static void workloop_wake_locked(struct workloop_waiter* waiter)
{
	waiter->woken = true;
	if (waiter->blocked) {
		__atomic_store_n(waiter->blocked, 1, __ATOMIC_RELEASE);
		LINUX_SYSCALL(__NR_futex, waiter->blocked, FUTEX_WAKE, 1, NULL, NULL, 0);
		waiter->blocked = NULL;
	}
}

static int workloop_change_waiter_locked(struct workloop* loop, struct kevent_qos_s* change,
	uint32_t command, int* blocked)
{
	bool deleting = (change->flags & EV_DELETE) != 0;
	if (change->ident == loop->batch.id || (change->fflags & NOTE_WL_UPDATE_QOS) ||
			(!deleting && !(change->flags & EV_DISABLE)) ||
			(command == NOTE_WL_SYNC_WAIT && ((change->fflags & NOTE_WL_END_OWNERSHIP) || !blocked)))
		return EINVAL;

	struct workloop_waiter* waiter = workloop_find_waiter_locked(loop, change->ident);
	if (!waiter && (deleting || !(change->flags & EV_ADD)))
		return ENOENT;

	int error = workloop_debounce(loop, change);
	if (error == ESTALE && (change->fflags & NOTE_WL_IGNORE_ESTALE))
		return 0;
	if (error)
		return error;

	if (deleting) {
		workloop_wake_locked(waiter);
		LIST_REMOVE(waiter, entry);
		sys_munmap(waiter, sizeof(*waiter));
		return 0;
	}

	if (!waiter) {
		waiter = sys_mmap(NULL, sizeof(*waiter), PROT_READ | PROT_WRITE,
			MAP_PRIVATE | MAP_ANON, -1, 0);
		if ((uintptr_t)waiter >= (uintptr_t)-4095)
			return ENOMEM;
		waiter->id = change->ident;
		LIST_INSERT_HEAD(&loop->waiters, waiter, entry);
	}
	if (command == NOTE_WL_SYNC_WAKE) {
		// More than one thread may add a wake for the same thread, for example to find out who owns
		// the workloop; the thread is simply woken (or kept woken) once
		if (!waiter->woken)
			workloop_wake_locked(waiter);
	} else if (!waiter->woken) {
		if (waiter->blocked)
			return EBUSY;
		*blocked = 0;
		waiter->blocked = blocked;
		waiter->blocked_tid = (int)LINUX_SYSCALL0(__NR_gettid);
		++loop->blocked_count;
	}
	return 0;
}

static int workloop_change_locked(struct workloop* loop, struct kevent_qos_s* change, int* blocked)
{
	if (change->filter != EVFILT_WORKLOOP) {
		if (loop->kq < 0) {
			if (!(change->flags & EV_ADD) || (change->flags & EV_DELETE))
				return ENOENT;
			int error = workloop_open_queue_locked(loop);
			if (error)
				return error;
		}
		long result = sys_kevent_qos(loop->kq, change, 1, NULL, 0,
			NULL, NULL, KEVENT_FLAG_ERROR_EVENTS);
		return result < 0 ? (int)-result : 0;
	}

	uint32_t command = change->fflags & NOTE_WL_COMMANDS_MASK;
	if (change->fflags & ~(command | NOTE_WL_UPDATES_MASK))
		return EINVAL;
	switch (command) {
	case NOTE_WL_THREAD_REQUEST:
		return workloop_change_request_locked(loop, change);
	case NOTE_WL_SYNC_WAIT:
	case NOTE_WL_SYNC_WAKE:
		return workloop_change_waiter_locked(loop, change, command, blocked);
	case NOTE_WL_SYNC_IPC:
		return workloop_change_sync_ipc_locked(loop, change);
	default:
		return ENOTSUP;
	}
}

static void workloop_complete(struct wq_kevent_data* delivery)
{
	struct workloop* loop = (void*)((char*)delivery - offsetof(struct workloop, delivery));
	libsimple_lock_lock(&workloop_lock);
	if (loop->detached) {
		sys_munmap(loop, sizeof(*loop));
		libsimple_lock_unlock(&workloop_lock);
		return;
	}
	for (int i = 0; i < delivery->nevents; ++i)
		workloop_change_locked(loop, &delivery->events[i], NULL);
	loop->inflight = false;
	int priority = workloop_prepare_locked(loop);
	workloop_remove_idle_locked(loop);
	libsimple_lock_unlock(&workloop_lock);

	if (priority)
		workq_enqueue_workloop(&loop->delivery, priority);
}

void workloop_postfork_child(struct wq_kevent_data* current_delivery, int forker_tid)
{
	libsimple_lock_init(&workloop_lock);
	if (workloop_pollfd >= 0) {
		LINUX_SYSCALL1(__NR_close, workloop_pollfd);
		LINUX_SYSCALL1(__NR_close, workloop_notifyfd);
		workloop_pollfd = -1;
		workloop_notifyfd = -1;
	}
	while (!LIST_EMPTY(&workloops)) {
		struct workloop* loop = LIST_FIRST(&workloops);
		LIST_REMOVE(loop, entry);
		while (!LIST_EMPTY(&loop->waiters)) {
			struct workloop_waiter* waiter = LIST_FIRST(&loop->waiters);
			LIST_REMOVE(waiter, entry);
			// A restarted futex wait in the surviving thread must fail its
			// comparison so that the child leaves the discarded workloop.
			if (waiter->blocked && waiter->blocked_tid == forker_tid)
				__atomic_store_n(waiter->blocked, 1, __ATOMIC_RELEASE);
			sys_munmap(waiter, sizeof(*waiter));
		}
		if (&loop->delivery == current_delivery) {
			// A callback may still be using its event buffer in the child.
			loop->detached = true;
		} else {
			sys_munmap(loop, sizeof(*loop));
		}
	}
}

static int workloop_wait(int* blocked)
{
	while (!__atomic_load_n(blocked, __ATOMIC_ACQUIRE)) {
		long result = LINUX_SYSCALL(__NR_futex, blocked, FUTEX_WAIT, 0, NULL, NULL, 0);
		if (result < 0) {
			int error = -errno_linux_to_bsd(result);
			if (error != EAGAIN)
				return error;
		}
	}
	return 0;
}

long sys_kevent_id(uint64_t id, const struct kevent_qos_s* changelist, int nchanges,
	struct kevent_qos_s* eventlist, int nevents, void* data_out, size_t* data_available,
	unsigned int flags)
{
	const unsigned int allowed = KEVENT_FLAG_IMMEDIATE | KEVENT_FLAG_ERROR_EVENTS |
		KEVENT_FLAG_STACK_DATA | KEVENT_FLAG_WORKLOOP | KEVENT_FLAG_DYNAMIC_KQ_MUST_EXIST |
		KEVENT_FLAG_DYNAMIC_KQ_MUST_NOT_EXIST;
	if (!id || id == UINT64_MAX || nchanges < 0 || nevents < 0 || (nchanges && !changelist) ||
			(nevents && !eventlist) || !(flags & KEVENT_FLAG_WORKLOOP))
		return -EINVAL;
	if (flags & ~allowed)
		return -ENOTSUP;

	libsimple_lock_lock(&workloop_lock);
	struct workloop* loop = workloop_find_locked(id);
	bool scan = nevents && !(flags & KEVENT_FLAG_ERROR_EVENTS);
	int result = 0;
	if (loop && (flags & KEVENT_FLAG_DYNAMIC_KQ_MUST_NOT_EXIST)) {
		result = -EEXIST;
	} else if (scan && (!loop || workq_current_delivery() != &loop->delivery)) {
		result = -EXDEV;
	} else if (!loop && (flags & KEVENT_FLAG_DYNAMIC_KQ_MUST_EXIST)) {
		result = -ENOENT;
	} else if (scan && !(flags & KEVENT_FLAG_IMMEDIATE)) {
		result = -ENOTSUP;
	} else if (!loop && nchanges && !(loop = workloop_create_locked(id))) {
		result = -ENOMEM;
	}

	int priority = 0;
	if (result == 0 && loop) {
		for (int i = 0; i < nchanges; ++i) {
			struct kevent_qos_s change = changelist[i];
			int blocked = 1;
			int error = workloop_change_locked(loop, &change, &blocked);
			if (blocked == 0) {
				long original_pid = LINUX_SYSCALL0(__NR_getpid);
				priority = workloop_prepare_locked(loop);
				libsimple_lock_unlock(&workloop_lock);
				if (priority)
					workq_enqueue_workloop(&loop->delivery, priority);
				error = workloop_wait(&blocked);

				// A signal handler can fork while this syscall is waiting.
				// That child no longer has the parent workloop.
				if (LINUX_SYSCALL0(__NR_getpid) != original_pid)
					return -EINTR;
				libsimple_lock_lock(&workloop_lock);
				struct workloop_waiter* waiter = workloop_find_waiter_locked(loop, change.ident);
				if (waiter && waiter->blocked == &blocked)
					waiter->blocked = NULL;
				if (__atomic_load_n(&blocked, __ATOMIC_ACQUIRE))
					error = 0;
				--loop->blocked_count;
			}
			if (!error && !(change.flags & EV_RECEIPT))
				continue;
			if (result == nevents) {
				if (error)
					result = -error;
				break;
			}
			change.flags |= EV_ERROR;
			change.data = error;
			eventlist[result++] = change;
		}

		if (scan && result == 0 && !loop->owner) {
			bool has_area = data_out && data_available;
			unsigned long initial = has_area ? *data_available : 0;
			unsigned long available = initial;
			result = workloop_collect_locked(loop, eventlist, nevents, true,
				data_out, has_area ? &available : NULL, flags);
			if (result >= 0 && available != initial)
				*data_available = available;
		}
		priority = workloop_prepare_locked(loop);
		workloop_remove_idle_locked(loop);
	}
	libsimple_lock_unlock(&workloop_lock);

	if (priority)
		workq_enqueue_workloop(&loop->delivery, priority);
	return result;
}

long sys_kqueue_workloop_ctl(uintptr_t cmd, uint64_t options, void* addr, size_t sz)
{
	const struct kqueue_workloop_params* params = addr;
	// The parameter block starts with its own size.
	if (sz < sizeof(params->kqwlp_version))
		return -EINVAL;
	if (!addr)
		return -EFAULT;
	size_t available = sz < sizeof(*params) ? sz : sizeof(*params);
	struct kqueue_workloop_params copy = { .kqwlp_id = 0 };
	__builtin_memcpy(&copy, params, available);
	if (copy.kqwlp_version != (int)sz)
		return -EINVAL;

	int result = 0;
	libsimple_lock_lock(&workloop_lock);
	struct workloop* loop = copy.kqwlp_id && copy.kqwlp_id != UINT64_MAX ?
		workloop_find_locked(copy.kqwlp_id) : NULL;
	switch (cmd) {
		case KQ_WORKLOOP_CREATE:
			if (!copy.kqwlp_flags) {
				result = -EINVAL;
			} else if (copy.kqwlp_flags & KQ_WORKLOOP_CREATE_WITH_BOUND_THREAD) {
				result = -ENOTSUP;
			} else if ((copy.kqwlp_flags & KQ_WORKLOOP_CREATE_SCHED_PRI) &&
					(copy.kqwlp_sched_pri < 1 || copy.kqwlp_sched_pri > 63)) {
				result = -EINVAL;
			} else if ((copy.kqwlp_flags & KQ_WORKLOOP_CREATE_SCHED_POL) &&
					copy.kqwlp_sched_pol != 1 /* timeshare */ && copy.kqwlp_sched_pol != 2 /* round robin */ &&
					copy.kqwlp_sched_pol != 4 /* fifo */) {
				result = -EINVAL;
			} else if ((copy.kqwlp_flags & KQ_WORKLOOP_CREATE_CPU_PERCENT) &&
					(copy.kqwlp_cpu_percent <= 0 || copy.kqwlp_cpu_percent > 100 ||
					copy.kqwlp_cpu_refillms <= 0 || copy.kqwlp_cpu_refillms > 0x00ffffff)) {
				result = -EINVAL;
			} else if (!copy.kqwlp_id || copy.kqwlp_id == UINT64_MAX) {
				result = -EINVAL;
			} else if (loop) {
				result = -EEXIST;
			} else if (!(loop = workloop_create_locked(copy.kqwlp_id))) {
				result = -ENOMEM;
			} else {
				// Scheduling attributes of a workloop have no effect on its emulated delivery.
				loop->created = true;
			}
			break;
		case KQ_WORKLOOP_DESTROY:
			if (!loop) {
				result = -ENOENT;
			} else if (!loop->created) {
				// Not created through this call, or already destroyed.
				result = -EINVAL;
			} else {
				loop->created = false;
				workloop_remove_idle_locked(loop);
			}
			break;
		default:
			break;
	}
	libsimple_lock_unlock(&workloop_lock);
	return result;
}

#else

long sys_kqueue_workloop_ctl(uintptr_t cmd, uint64_t options, void* addr, size_t sz)
{
	return -ENOSYS;
}

long sys_kevent_id(uint64_t id, const struct kevent_qos_s* changelist, int nchanges,
	struct kevent_qos_s* eventlist, int nevents, void* data_out, size_t* data_available,
	unsigned int flags)
{
	return -ENOSYS;
}

#endif
