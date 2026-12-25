#ifndef LINUX_KEVENT64_H
#define LINUX_KEVENT64_H

struct kevent64_s;
struct kevent_qos_s;
struct timespec;

long sys_kevent64(int kq, const struct kevent64_s *changelist, int nchanges,
			struct kevent64_s *eventlist, int nevents, unsigned int flags,
			const struct timespec *timeout);

long sys_kevent64_qos(int kq, const struct kevent64_s *changelist, int nchanges,
			struct kevent64_s *eventlist, int nevents, unsigned int flags,
			const struct timespec *timeout,
			const struct kevent_qos_s *change_qos, struct kevent_qos_s *event_qos);

long sys_kevent64_qos_data(int kq, const struct kevent64_s *changelist, int nchanges,
			struct kevent64_s *eventlist, int nevents, unsigned int flags,
			const struct timespec *timeout,
			const struct kevent_qos_s *change_qos, struct kevent_qos_s *event_qos,
			void *data_out, unsigned long *data_available);

#endif // LINUX_KEVENT64_H
