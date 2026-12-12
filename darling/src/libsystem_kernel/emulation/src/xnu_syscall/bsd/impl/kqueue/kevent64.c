#include <darling/emulation/xnu_syscall/bsd/impl/kqueue/kevent64.h>

#include <stdbool.h>
#include <stddef.h>
#include <sys/errno.h>
#include <darling/emulation/xnu_syscall/bsd/impl/kqueue/kevent_qos.h>

#include <darling/emulation/common/base.h>
#include <darling/emulation/conversion/errno.h>
#include <darling/emulation/linux_premigration/linux-syscalls/linux.h>

// Same prototype as libkqueue's strong definition; see kevent.c for why it is not "...".
int __attribute__((weak)) __attribute__((visibility("default"))) kevent64_impl(int kq, const struct kevent64_s *changelist,
			int nchanges, struct kevent64_s *eventlist, int nevents, unsigned int flags,
			const struct timespec *timeout) { return -ENOSYS; }

__attribute__((weak, visibility("default")))
int kevent64_qos_impl(int kq, const struct kevent64_s *changelist, int nchanges,
			struct kevent64_s *eventlist, int nevents, unsigned int flags,
			const struct timespec *timeout,
			const struct kevent_qos_s *change_qos, struct kevent_qos_s *event_qos)
{
	int count = kevent64_impl(kq, changelist, nchanges, eventlist, nevents, flags, timeout);
	if (event_qos) {
		for (int i = 0; i < count; ++i)
			event_qos[i].qos = 0;
	}
	return count;
}

#if !defined(VARIANT_DYLD) && !defined(__ppc__)
extern const int kevent64_qos_returns_message_priority __attribute__((weak_import));
#endif

long sys_kevent64_qos(int kq, const struct kevent64_s *changelist, int nchanges,
			struct kevent64_s *eventlist, int nevents, unsigned int flags,
			const struct timespec *timeout,
			const struct kevent_qos_s *change_qos, struct kevent_qos_s *event_qos)
{
	int ret = kevent64_qos_impl(kq, changelist, nchanges, eventlist, nevents, flags, timeout,
		change_qos, event_qos);
	bool has_message_priority = false;
#if !defined(VARIANT_DYLD) && !defined(__ppc__)
	has_message_priority = &kevent64_qos_returns_message_priority != NULL && kevent64_qos_returns_message_priority;
#endif
	if (event_qos && !has_message_priority) {
		for (int i = 0; i < ret; ++i)
			event_qos[i].ext[2] = 0;
	}
	return ret == -1 ? -errno : ret;
}

long sys_kevent64(int kq, const struct kevent64_s *changelist, int nchanges,
			struct kevent64_s *eventlist, int nevents, unsigned int flags,
			const struct timespec *timeout)
{
	int ret = kevent64_impl(kq, changelist, nchanges, eventlist, nevents, flags, timeout);
	if (ret < 0)
		ret = -errno;
	return ret;
}
