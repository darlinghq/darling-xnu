#ifndef DARLING_EMULATION_NOSIGPIPE_H
#define DARLING_EMULATION_NOSIGPIPE_H

#include <stdbool.h>

#include <darling/emulation/conversion/signal/duct_signals.h>

// Darwin's SO_NOSIGPIPE option of a socket and F_SETNOSIGPIPE of any
// descriptor: a write fails with EPIPE without raising SIGPIPE when the other
// end has gone. For sockets Linux has MSG_NOSIGNAL per call, for pipes it has
// nothing, so the option is kept here, per descriptor, and the write paths
// ask for MSG_NOSIGNAL or use the guard below while it is set.

// Returns 1 if the option is set on fd, else 0.
int nosigpipe_get(int fd);

// Sets or clears the option. Returns 0, or a negative Darwin errno if fd
// cannot be tracked.
long nosigpipe_set(int fd, int on);

// Descriptor bookkeeping: close (called before the descriptor is closed) and
// dup/dup2/F_DUPFD (called after newfd was created; newfd shares oldfd's
// open file and so its option). Until the call returns, a thread that uses
// newfd already sees the option as it was left by the previous owner of the
// number.
void nosigpipe_close(int fd);
void nosigpipe_dup(int oldfd, int newfd);

// A descriptor was just created at fd (socket, socketpair, pipe): forget whatever an
// earlier owner of the number left behind. A descriptor can be closed behind
// this module's back (by a forked child's guard table, or by the host under
// FEX), so close() is not enough. accept() uses nosigpipe_dup() from the
// listener instead, as the accepted socket inherits the option.
void nosigpipe_created(int fd);

// Around a host call that raises SIGPIPE and has no flag against it. begin
// blocks the signal for this thread. end restores the mask, after taking back
// the signal if the call may have raised it: it failed with EPIPE, or it wrote
// less than asked because the reader went away in the middle. One that was
// pending before stays.
struct nosigpipe_guard
{
	linux_sigset_t mask;
	bool pending;
};
void nosigpipe_guard_begin(struct nosigpipe_guard* guard);
void nosigpipe_guard_end(const struct nosigpipe_guard* guard, bool may_have_raised);

#endif // DARLING_EMULATION_NOSIGPIPE_H
