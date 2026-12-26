#include <darling/emulation/linux_premigration/ext/for-libkqueue.h>

#include <sys/errno.h>

#include <darling/emulation/linux_premigration/linux-syscalls/linux.h>
#include <darling/emulation/conversion/errno.h>
#include <darling/emulation/conversion/network/getsockopt.h>
#include <darling/emulation/conversion/signal/duct_signals.h>
#include <darling/emulation/linux_premigration/signal/sigexc.h>

#include <darlingserver/rpc.h>
#include <darling/emulation/common/internal_fd.h>

#define LINUX_IPPROTO_TCP 6
#define LINUX_TCP_INFO 11
// Linux values: socket() types and getsockopt()/sendto() arguments.
#define L_SOL_SOCKET 1
#define L_SO_TYPE 3
#define L_SO_ACCEPTCONN 30
#define L_SOCK_STREAM 1
#define L_MSG_DONTWAIT 0x40
#define L_MSG_NOSIGNAL 0x4000

int _dserver_rpc_kqchan_mach_port_open_4libkqueue(uint32_t port_name, void* receive_buffer, uint64_t receive_buffer_size, uint64_t saved_filter_flags, int* out_socket) {
	return dserver_rpc_kqchan_mach_port_open(port_name, receive_buffer, receive_buffer_size, saved_filter_flags, out_socket);
};

int _dserver_rpc_kqchan_proc_open_4libkqueue(int32_t pid, uint32_t flags, int* out_socket) {
	return dserver_rpc_kqchan_proc_open(pid, flags, out_socket);
};

int _dup_4libkqueue(int fd) {
	int ret;

	ret = LINUX_SYSCALL1(__NR_dup, fd);
	if (ret < 0)
		ret = errno_linux_to_bsd(ret);

	return ret;
};

int _internal_fd_4libkqueue(int fd) {
	return darling_internal_fd(fd);
};

// x86Sim: from willi/darling-xnu#8: EVFILT_SOCK's view of a socket (sostate.h)
int _socket_state_4libkqueue(int fd, struct socket_state_4libkqueue* state) {
	return socket_state(fd, state);
};

int _socket_error_4libkqueue(int fd, int linux_error) {
	return socket_error(fd, linux_error);
};

void _socket_watch_4libkqueue(int fd, int delta) {
	socket_watch(fd, delta);
};

void _socket_park_4libkqueue(int delta) {
	__atomic_add_fetch(&socket_parked, delta, __ATOMIC_SEQ_CST);
};

int _signal_watch_4libkqueue(int signum, int eventfd) {
	int linux_signum = signum_bsd_to_linux(signum);
	if (linux_signum <= 0)
		return -EINVAL;
	return sigexc_kqueue_watch(linux_signum, eventfd);
};

void _signal_unwatch_4libkqueue(int signum, int eventfd) {
	int linux_signum = signum_bsd_to_linux(signum);
	if (linux_signum > 0)
		sigexc_kqueue_unwatch(linux_signum, eventfd);
};

int _tcp_state_4libkqueue(int fd) {
	// Linux's struct tcp_info begins with tcpi_state; the kernel copies no
	// more than the length given.
	unsigned char info[8];
	unsigned int length = sizeof(info);
	int ret;

#ifdef __NR_socketcall
	ret = LINUX_SOCKETCALL(LINUX_SYS_GETSOCKOPT, fd, LINUX_IPPROTO_TCP, LINUX_TCP_INFO, info, &length, 0);
#else
	ret = LINUX_SYSCALL(__NR_getsockopt, fd, LINUX_IPPROTO_TCP, LINUX_TCP_INFO, info, &length);
#endif
	if (ret < 0)
		return errno_linux_to_bsd(ret);
	if (length < 1)
		return -ENOPROTOOPT;
	return info[0];
};

static int socket_int_option(int fd, int name) {
	int value = 0;
	unsigned int len = sizeof(value);
#ifdef __NR_socketcall
	long ret = LINUX_SOCKETCALL(15 /* getsockopt */, fd, L_SOL_SOCKET, name, (long)&value, (long)&len, 0);
#else
	long ret = LINUX_SYSCALL(__NR_getsockopt, fd, L_SOL_SOCKET, name, &value, &len);
#endif
	return ret < 0 ? -1 : value;
}

int _socket_write_closed_4libkqueue(int fd) {
	// an empty datagram would reach the peer, so only streams can be asked
	if (socket_int_option(fd, L_SO_TYPE) != L_SOCK_STREAM || socket_int_option(fd, L_SO_ACCEPTCONN) != 0)
		return 0;

	// a stream takes an empty send without sending anything, and refuses it with EPIPE once shut down
#ifdef __NR_socketcall
	long ret = LINUX_SOCKETCALL(11 /* sendto */, fd, 0, 0, L_MSG_DONTWAIT | L_MSG_NOSIGNAL, 0, 0);
#else
	long ret = LINUX_SYSCALL6(__NR_sendto, fd, 0, 0, L_MSG_DONTWAIT | L_MSG_NOSIGNAL, 0, 0);
#endif
	return ret == -32 /* Linux EPIPE */;
}
