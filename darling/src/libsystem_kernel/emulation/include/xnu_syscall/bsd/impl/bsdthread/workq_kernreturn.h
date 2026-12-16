#ifndef WORKQ_KERNRETURN_H
#define WORKQ_KERNRETURN_H

#define PRIVATE 1
#include <sys/event.h>

// Darling specific
#define WQOPS_QUEUE_REQTHREAD_FOR_KEVENT  0x100020

// A kevent delivery handed to a workqueue thread. It lives on the stack of
// the thread in kevent_qos() that waits on `sem` until the worker returns.
struct wq_kevent_data
{
	struct kevent_qos_s* events; // events in; returned events out
	int nevents;                 // number of events in; returned events out
	int capacity;                // room in `events` for returned events
	int sem;
	void (*completed)(struct wq_kevent_data*);
	// owned by the workqueue code while the request is queued:
	int flags;
	struct wq_kevent_data* next;
};

struct timespec;

long sys_workq_kernreturn(int options, void* item, int affinity, int prio);

#if !defined(VARIANT_DYLD) && !defined(__ppc__)
void workq_enqueue_workloop(struct wq_kevent_data* delivery, int priority);
struct wq_kevent_data* workq_current_delivery(void);
void workloop_postfork_child(struct wq_kevent_data* current_delivery, int forker_tid);
#endif

void workq_postfork_child(int forker_tid);

int sem_down(int* sem, int timeout);
void sem_up(int* sem);

#endif // WORKQ_KERNRETURN_H
