/*
 * This file is part of Darling.
 *
 * Copyright (C) 2026 Lubos Dolezel
 *
 * Darling is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * Darling is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with Darling.  If not, see <http://www.gnu.org/licenses/>.
 */

#include <darling/emulation/linux_premigration/resources/dserver-rpc-ring.h>

#if !defined(VARIANT_DYLD) && (defined(__i386__) || defined(__x86_64__))

#include <darling/emulation/linux_premigration/resources/dserver-rpc-defs.h>
#include <darling/emulation/common/guarded/table.h>
#include <darling/emulation/common/tsd.h>
#include <darling/emulation/conversion/fcntl/fcntl.h>
#include <darling/emulation/conversion/mman/duct_mman.h>
#include <darling/emulation/conversion/network/duct.h>
#include <darling/emulation/xnu_syscall/bsd/impl/bsdthread/bsdthread_register.h>
#include <darlingserver/rpc-ring.h>
#include <unistd.h>
#include <poll.h>
#include <darling/emulation/linux_premigration/ext/futex.h>

static bool pthread_cleanup_available;

void dserver_ring_enable(void)
{
	__atomic_store_n(&pthread_cleanup_available, true, __ATOMIC_RELEASE);
}

struct ring_state {
	struct dserver_rpc_ring_pair* pair;
	int doorbell;
	bool futex_replies;
	uint32_t requests;
	uint32_t replies;
};

#define RING_UNAVAILABLE ((void*)1)

static void* ring_map(size_t size, int flags, int fd)
{
#if __i386__
	long result = LINUX_SYSCALL(__NR_mmap2, NULL, size, LINUX_PROT_READ | LINUX_PROT_WRITE, flags, fd, 0);
#else
	long result = LINUX_SYSCALL(__NR_mmap, NULL, size, LINUX_PROT_READ | LINUX_PROT_WRITE, flags, fd, 0);
#endif
	if ((unsigned long)result >= (unsigned long)-4095) {
		return NULL;
	}
	if (LINUX_SYSCALL(__NR_madvise, result, size, LINUX_MADV_DONTFORK) < 0) {
		LINUX_SYSCALL(__NR_munmap, result, size);
		return NULL;
	}
	return (void*)result;
}

static void forget_ring(struct ring_state* state)
{
	_pthread_setspecific_direct(__PTK_DARLING_RPC_RING, RING_UNAVAILABLE);
	guard_table_remove(state->doorbell);
	dserver_rpc_hooks_close_fd(state->doorbell);
	LINUX_SYSCALL(__NR_munmap, state->pair, sizeof(*state->pair));
	LINUX_SYSCALL(__NR_munmap, state, sizeof(*state));
}

static bool block_lane_signals(linux_sigset_t* saved)
{
	// These fd-free calls are short and have no upcalls. Defer Linux-only
	// signals too, so no handler reenters the lane until its reply is read.
	linux_sigset_t mask = ~(linux_sigset_t)0;
	return LINUX_SYSCALL(__NR_rt_sigprocmask, 0, &mask, saved, sizeof(*saved)) == 0;
}

void dserver_ring_thread_exit(void)
{
	linux_sigset_t saved;
	if (!block_lane_signals(&saved)) {
		return;
	}
	struct ring_state* state = _pthread_getspecific_direct(__PTK_DARLING_RPC_RING);
	if (state && state != RING_UNAVAILABLE) {
		forget_ring(state);
	}
	dserver_rpc_hooks_atomic_end(&saved);
}

void dserver_ring_postfork_child(void)
{
	// MADV_DONTFORK removed the mappings. The guard table will close all the
	// parent's doorbells, including those from threads the child didn't inherit.
	_pthread_setspecific_direct(__PTK_DARLING_RPC_RING, RING_UNAVAILABLE);
}

void dserver_ring_postfork_checkin(void)
{
	_pthread_setspecific_direct(__PTK_DARLING_RPC_RING, NULL);
}

static long ring_recvmsg(int fd, struct linux_msghdr* message)
{
#if __i386__
	return LINUX_SYSCALL(__NR_socketcall, LINUX_SYS_RECVMSG, ((long[6]){fd, (long)message, LINUX_MSG_CMSG_CLOEXEC}));
#else
	return LINUX_SYSCALL(__NR_recvmsg, fd, message, LINUX_MSG_CMSG_CLOEXEC);
#endif
}

static void adopt_ring(const int fds[2], uint32_t version)
{
	const int seals = LINUX_F_SEAL_SHRINK | LINUX_F_SEAL_GROW | LINUX_F_SEAL_SEAL;
	long actual_seals = LINUX_SYSCALL(__NR_fcntl, fds[0], LINUX_F_GET_SEALS, 0);
	if (actual_seals < 0 || (actual_seals & seals) != seals ||
		LINUX_SYSCALL(__NR_lseek, fds[0], 0, SEEK_END) != sizeof(struct dserver_rpc_ring_pair)) {
		return;
	}

	struct ring_state* state = ring_map(sizeof(*state), LINUX_MAP_PRIVATE | LINUX_MAP_ANONYMOUS, -1);
	if (!state) {
		return;
	}

	state->pair = ring_map(sizeof(*state->pair), LINUX_MAP_SHARED, fds[0]);
	if (!state->pair) {
		LINUX_SYSCALL(__NR_munmap, state, sizeof(*state));
		return;
	}

	if (guard_table_add(fds[1], guard_flag_prevent_close | guard_flag_close_on_fork, NULL) < 0) {
		LINUX_SYSCALL(__NR_munmap, state->pair, sizeof(*state->pair));
		LINUX_SYSCALL(__NR_munmap, state, sizeof(*state));
		return;
	}

	state->doorbell = fds[1];
	state->futex_replies = version == DSERVER_RPC_RING_FUTEX_VERSION;
	_pthread_setspecific_direct(__PTK_DARLING_RPC_RING, state);
}

static int negotiate_ring(int socket, uint32_t* port)
{
	const struct linux_sockaddr_un* server = dserver_rpc_hooks_get_server_address();
	// The enrolled supervisor binds through its checked directory descriptor.
	// Its reply carries that bind name, while mldr reaches the same socket by
	// this path inside the guest root. Use the existing datagram RPC in this
	// mode so the general ring handshake can keep validating its sender name.
	static const char enrolled_socket[] = "/private/var/run/darling-container/server.sock";
	if (memcmp(server->sun_path, enrolled_socket, sizeof(enrolled_socket)) == 0) {
		return 0;
	}

	const struct {
		dserver_rpc_call_host_self_trap_t call;
		struct dserver_rpc_ring_offer offer;
	} request = {
		.call.header = {
			.number = dserver_callnum_host_self_trap,
			.pid = dserver_rpc_hooks_get_pid(),
			.tid = dserver_rpc_hooks_get_tid(),
			.architecture = dserver_rpc_hooks_get_architecture(),
		},
		.offer = { DSERVER_RPC_RING_MAGIC, DSERVER_RPC_RING_FUTEX_VERSION },
	};
	struct iovec iov = { (void*)&request, sizeof(request) };
	struct linux_msghdr message = {
		.msg_name = (void*)server,
		.msg_namelen = sizeof(*server),
		.msg_iov = &iov,
		.msg_iovlen = 1,
	};
	long length;
	do {
		length = dserver_rpc_hooks_send_message(socket, &message);
	} while (length == -LINUX_EINTR);
	if (length != sizeof(request)) {
		return 0;
	}

	struct {
		dserver_rpc_reply_host_self_trap_t reply;
		struct dserver_rpc_ring_offer agreement;
	} result = {0};
	iov.iov_base = &result;
	iov.iov_len = sizeof(result);
	struct linux_sockaddr_un sender;
	_Alignas(struct linux_cmsghdr) unsigned char control[LINUX_CMSG_SPACE(2 * sizeof(int))];
	do {
		sender = (struct linux_sockaddr_un){0};
		message.msg_name = &sender;
		message.msg_namelen = sizeof(sender);
		message.msg_control = control;
		message.msg_controllen = sizeof(control);
		length = ring_recvmsg(socket, &message);
	} while (length == -LINUX_EINTR);

	// After sending the offer, do not repeat host_self on failure. It can
	// have acquired a send right even when the handshake cannot be used.
	*port = 0;
	if (length < 0) {
		return 1;
	}

	struct linux_cmsghdr* cmsg = DSERVER_RPC_HOOKS_CMSG_FIRSTHDR(&message);
	if (length >= sizeof(result.reply) && !(message.msg_flags & LINUX_MSG_TRUNC) &&
		result.reply.header.number == dserver_callnum_host_self_trap &&
		result.reply.header.code == 0 && sender.sun_family == server->sun_family &&
		!memcmp(sender.sun_path, server->sun_path, sizeof(sender.sun_path))) {
		*port = result.reply.body.port_name;
		if (length == sizeof(result) && !(message.msg_flags & LINUX_MSG_CTRUNC) &&
			result.agreement.magic == DSERVER_RPC_RING_MAGIC &&
			(result.agreement.version == DSERVER_RPC_RING_VERSION || result.agreement.version == DSERVER_RPC_RING_FUTEX_VERSION) &&
			cmsg && cmsg->cmsg_level == LINUX_SOL_SOCKET && cmsg->cmsg_type == DSERVER_RPC_HOOKS_SCM_RIGHTS &&
			cmsg->cmsg_len == LINUX_CMSG_LEN(2 * sizeof(int))) {
			int fds[2];
			memcpy(fds, DSERVER_RPC_HOOKS_CMSG_DATA(cmsg), sizeof(fds));
			adopt_ring(fds, result.agreement.version);
			dserver_rpc_hooks_close_fd(fds[0]);
			if (_pthread_getspecific_direct(__PTK_DARLING_RPC_RING) == RING_UNAVAILABLE) {
				dserver_rpc_hooks_close_fd(fds[1]);
			}
			return 1;
		}
	}

	// The receive buffer can hold only one rights message. Release any
	// descriptors it contained, including a truncated or declined offer.
	if (cmsg && cmsg->cmsg_level == LINUX_SOL_SOCKET && cmsg->cmsg_type == DSERVER_RPC_HOOKS_SCM_RIGHTS &&
		cmsg->cmsg_len >= LINUX_CMSG_LEN(0) && cmsg->cmsg_len <= message.msg_controllen) {
		size_t bytes = cmsg->cmsg_len - LINUX_CMSG_LEN(0);
		for (size_t offset = 0; offset + sizeof(int) <= bytes; offset += sizeof(int)) {
			int fd;
			memcpy(&fd, DSERVER_RPC_HOOKS_CMSG_DATA(cmsg) + offset, sizeof(fd));
			dserver_rpc_hooks_close_fd(fd);
		}
	}
	return 1;
}

static bool wait_for_futex_reply(const struct ring_state* state)
{
	uint32_t* completion = &state->pair->completion;
	// Shared futex waits do not notice daemon exit. Keep the existing
	// doorbell as a liveness handle and check it periodically while parked.
	const struct { long seconds, nanoseconds; } timeout = {0, 20 * 1000 * 1000};
	for (;;) {
		uint32_t phase = __atomic_load_n(completion, __ATOMIC_ACQUIRE);
		if (phase != DSERVER_RPC_RING_WAITING) {
			return phase == DSERVER_RPC_RING_READY;
		}
		long status = LINUX_SYSCALL(__NR_futex, completion, FUTEX_WAIT,
			DSERVER_RPC_RING_WAITING, &timeout, NULL, 0);
		if (status == -LINUX_EAGAIN || status == -LINUX_EINTR) {
			continue;
		}
		if (status != 0 && status != -LINUX_ETIMEDOUT) {
			return false;
		}
		if (__atomic_load_n(completion, __ATOMIC_ACQUIRE) == DSERVER_RPC_RING_READY) {
			return true;
		}
		struct pollfd doorbell = { .fd = state->doorbell };
		if (LINUX_SYSCALL(__NR_poll, &doorbell, 1, 0) != 0) {
			return false;
		}
	}
}

static int ring_get_port(struct ring_state* state, dserver_callnum_t number, uint32_t* port)
{
	const dserver_rpc_callhdr_t request = { .number = number };
	__atomic_store_n(&state->pair->completion, DSERVER_RPC_RING_RUNNING, __ATOMIC_RELAXED);
	if (dserver_rpc_ring_push(&state->pair->requests, &state->requests, &request, sizeof(request)) != DSERVER_RPC_RING_OK) {
		forget_ring(state);
		return 0;
	}

	uint8_t wake = DSERVER_RPC_RING_WAKE;
	long result;
	do {
#if __i386__
		result = LINUX_SYSCALL(__NR_socketcall, LINUX_SYS_SENDTO,
			((long[6]){state->doorbell, (long)&wake, sizeof(wake), LINUX_MSG_NOSIGNAL, 0, 0}));
#else
		result = LINUX_SYSCALL(__NR_sendto, state->doorbell, &wake, sizeof(wake), LINUX_MSG_NOSIGNAL, NULL, 0);
#endif
	} while (result == -LINUX_EINTR);

	if (result != sizeof(wake)) {
		forget_ring(state);
		return 0;
	}

	// Briefly poll for a reply already in flight. Either side can win the
	// transition to WAITING/READY. Only a client that armed must read a wake.
	for (unsigned spin = 0; spin < 96; ++spin) {
		if (__atomic_load_n(&state->pair->completion, __ATOMIC_ACQUIRE) == DSERVER_RPC_RING_READY) {
			break;
		}
		__asm__ volatile("pause");
	}
	bool completed = true;
	if (dserver_rpc_ring_arm_wait(state->pair)) {
		if (state->futex_replies) {
			completed = wait_for_futex_reply(state);
		} else {
			do {
				result = LINUX_SYSCALL(__NR_read, state->doorbell, &wake, sizeof(wake));
			} while (result == -LINUX_EINTR);
			completed = result == sizeof(wake) && wake == DSERVER_RPC_RING_WAKE;
		}
	}

	// A successfully rung doorbell might have reached dispatch. Only fall
	// back before it was sent, so a call cannot acquire the same right twice.
	dserver_rpc_reply_host_self_trap_t reply;
	uint32_t length;
	if (completed &&
		dserver_rpc_ring_pop(&state->pair->replies, &state->replies, &reply, sizeof(reply), &length) == DSERVER_RPC_RING_OK &&
		length == sizeof(reply) && reply.header.number == number) {
		*port = reply.header.code == 0 ? reply.body.port_name : 0;
	} else {
		*port = 0;
		forget_ring(state);
	}
	return 1;
}

int dserver_ring_get_port(dserver_callnum_t number, uint32_t* port)
{
	if (!bsdthread_registered() || !__atomic_load_n(&pthread_cleanup_available, __ATOMIC_ACQUIRE)) {
		return 0;
	}
	struct ring_state* state = _pthread_getspecific_direct(__PTK_DARLING_RPC_RING);
	if (state == RING_UNAVAILABLE || (!state && number != dserver_callnum_host_self_trap)) {
		return 0;
	}

	linux_sigset_t saved;
	if (!block_lane_signals(&saved)) {
		return 0;
	}

	// A signal before the mask took effect may have opened or closed a
	// lane. Only use the pointer read with the mask in force.
	state = _pthread_getspecific_direct(__PTK_DARLING_RPC_RING);
	int handled = 0;
	if (state && state != RING_UNAVAILABLE) {
		handled = ring_get_port(state, number, port);
	} else if (!state && number == dserver_callnum_host_self_trap) {
		_pthread_setspecific_direct(__PTK_DARLING_RPC_RING, RING_UNAVAILABLE);
		handled = negotiate_ring(mach_driver_get_fd(), port);
	}
	dserver_rpc_hooks_atomic_end(&saved);
	return handled;
}

#else

int dserver_ring_get_port(dserver_callnum_t number, uint32_t* port) { return 0; }
void dserver_ring_postfork_child(void) {}
void dserver_ring_postfork_checkin(void) {}
void dserver_ring_thread_exit(void) {}
void dserver_ring_enable(void) {}

#endif
