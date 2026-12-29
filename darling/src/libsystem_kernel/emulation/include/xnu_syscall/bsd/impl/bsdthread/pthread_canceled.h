#ifndef PTHREAD_CANCELED_H
#define PTHREAD_CANCELED_H

#include <stdbool.h>

#include <stdint.h>

// The TSD slot __PTK_DARLING_CANCEL_MARKED is shared with darlingserver (see set_thread_handles()).
// darlingserver sets its first byte when it marks the thread for cancellation.
// The thread sets its second byte while it blocks in a cancelable syscall, which tells darlingserver
// to interrupt the syscall (with SIGNAL_SIGEXC_SUSPEND) when it marks the thread.
// The thread keeps its third byte set while it has cancellation disabled (for other threads of the
// process, which read the slot to tell whether the thread is about to act on a mark).
#define PTHREAD_CANCEL_MARKED_BYTE   0
#define PTHREAD_CANCEL_WAITING_BYTE  1
#define PTHREAD_CANCEL_DISABLED_BYTE 2

long sys_pthread_canceled(int action);
bool pthread_testcancel_presyscall(void);

// makes a Linux syscall that blocks at a cancellation point (e.g. a futex wait), so that marking the thread
// for cancellation ends it: if the thread is (or becomes) marked before or while the syscall blocks,
// it returns -LINUX_EINTR, unless cancellation is disabled
long pthread_cancelable_syscall(long a1, long a2, long a3, long a4, long a5, long a6, int nr);

// for the blocking calls of the BSD syscall layer, with `cancelable` as pthread_cancelable_syscall(): if the
// syscall is interrupted but the thread is not to be cancelled and no handler of the guest has run (e.g.
// cancellation is disabled, the thread has already acted on the cancel, or the signal is ignored), it makes the
// syscall again. A timeout has to be one that Linux updates (ppoll(), pselect6()) or an absolute one; the
// timeout of a socket (SO_RCVTIMEO, SO_SNDTIMEO) starts again.
long pthread_syscall_restart(bool cancelable, long a1, long a2, long a3, long a4, long a5, long a6, int nr);

// For a wait that XNU makes abort-safe, such as a Mach message wait: marking the thread for cancellation while it
// waits (with cancellation enabled) ends the wait, as XNU's thread_abort_safely() does. Unlike a cancellation point,
// a mark made before the wait does not end it. The wait must be a syscall that a signal handler interrupts even
// with SA_RESTART. pthread_abortable_wait_end() tells whether the wait was ended that way.
struct pthread_abortable_wait
{
	volatile uint8_t* slot;
	uint8_t was_waiting;
	bool marked_before;
};

void pthread_abortable_wait_begin(struct pthread_abortable_wait* wait);
bool pthread_abortable_wait_end(struct pthread_abortable_wait* wait, long ret);

// for the handler of the signal that darlingserver interrupts a cancelable syscall with:
// takes the interrupted instruction pointer and returns the one to resume at
uintptr_t pthread_cancelable_syscall_interrupted(uintptr_t ip);

#endif // PTHREAD_CANCELED_H
