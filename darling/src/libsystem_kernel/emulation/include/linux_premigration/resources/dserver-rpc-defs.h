#include <stddef.h>
#include <sys/_types/_iovec_t.h>

#include <darling/emulation/xnu_syscall/bsd/impl/network/recvmsg.h>
#include <darling/emulation/xnu_syscall/bsd/impl/network/sendmsg.h>
#include <darling/emulation/xnu_syscall/bsd/impl/network/getsockopt.h>
#include <darling/emulation/xnu_syscall/bsd/impl/network/sendto.h>
#include <darling/emulation/common/base.h>
#include <darling/emulation/conversion/duct_errno.h>
#include <darling/emulation/conversion/network/getsockopt.h>
#include <darling/emulation/conversion/network/duct.h>
#include <darling/emulation/other/mach/lkm.h>
#include <darling/emulation/linux_premigration/elfcalls_wrapper.h>
#include <darling/emulation/common/simple.h>
#include <darling/emulation/conversion/signal/duct_signals.h>
#include <darling/emulation/xnu_syscall/bsd/impl/unistd/close.h>
#include <darling/emulation/linux_premigration/linux-syscalls/linux.h>
#include <darling/emulation/conversion/mman/duct_mman.h>
#include <darling/emulation/xnu_syscall/bsd/impl/mman/mman.h>

#include <darlingserver/rpc-supplement.h>

#include <rtsig.h>

#ifndef DSERVER_RPC_HOOKS_ARCHITECTURE
#define DSERVER_RPC_HOOKS_ARCHITECTURE 1
enum dserver_rpc_architecture {
	dserver_rpc_architecture_invalid,
	dserver_rpc_architecture_i386,
	dserver_rpc_architecture_x86_64,
	dserver_rpc_architecture_arm32,
	dserver_rpc_architecture_arm64,
	dserver_rpc_architecture_ppc,
};

typedef enum dserver_rpc_architecture dserver_rpc_architecture_t;
#endif

extern void* memcpy(void* dest, const void* src, __SIZE_TYPE__ n);

LINUX_ABI_BEGIN
struct linux_sockaddr_un {
	unsigned short int sun_family;
	char sun_path[108];
};
LINUX_ABI_END

#ifdef LINUX_ABI_GUEST_BIG_ENDIAN
// The RPC code builds its messages in the guest's byte order (the same layout as the i386 Linux one), and the hooks
// that send and receive them convert the headers and the descriptors to the Linux order and back.
#define dserver_rpc_hooks_msghdr_t struct bsd_msghdr
#define dserver_rpc_hooks_iovec_t struct iovec
#define dserver_rpc_hooks_cmsghdr_t struct bsd_cmsghdr
#define DSERVER_RPC_HOOKS_CMSG_SPACE BSD_CMSG_SPACE
#define DSERVER_RPC_HOOKS_CMSG_LEN BSD_CMSG_LEN
#else
#define dserver_rpc_hooks_msghdr_t struct linux_msghdr
#define dserver_rpc_hooks_iovec_t struct iovec
#define dserver_rpc_hooks_cmsghdr_t struct linux_cmsghdr
#define DSERVER_RPC_HOOKS_CMSG_SPACE LINUX_CMSG_SPACE
#define DSERVER_RPC_HOOKS_CMSG_LEN LINUX_CMSG_LEN
#endif
#define DSERVER_RPC_HOOKS_CMSG_FIRSTHDR(msghdr) ({ \
		dserver_rpc_hooks_msghdr_t* _msghdr = (msghdr); \
		(_msghdr->msg_controllen >= sizeof(dserver_rpc_hooks_cmsghdr_t)) ? ((dserver_rpc_hooks_cmsghdr_t*)(_msghdr->msg_control)) : NULL; \
	})
#define DSERVER_RPC_HOOKS_SOL_SOCKET LINUX_SOL_SOCKET
#define DSERVER_RPC_HOOKS_SCM_RIGHTS 1
#define DSERVER_RPC_HOOKS_CMSG_DATA(cmsghdr) (&(cmsghdr)->cmsg_data[0])
#define DSERVER_RPC_HOOKS_ATTRIBUTE static

#define dserver_rpc_hooks_get_pid() ((int)LINUX_SYSCALL0(__NR_getpid))

#define dserver_rpc_hooks_get_tid() ((int)LINUX_SYSCALL(__NR_gettid))

#if __x86_64__
	#define dserver_rpc_hooks_get_architecture() dserver_rpc_architecture_x86_64
#elif __i386__
	#define dserver_rpc_hooks_get_architecture() dserver_rpc_architecture_i386
#elif __aarch64__
	#define dserver_rpc_hooks_get_architecture() dserver_rpc_architecture_arm64
#elif __ppc__
	#define dserver_rpc_hooks_get_architecture() dserver_rpc_architecture_ppc
#elif __arm__
	#define dserver_rpc_hooks_get_architecture() dserver_rpc_architecture_arm32
#else
	#define dserver_rpc_hooks_get_architecture() dserver_rpc_architecture_invalid
#endif

#define dserver_rpc_hooks_get_server_address() ((void*)__dserver_socket_address())

#define dserver_rpc_hooks_get_server_address_length() sizeof(struct linux_sockaddr_un)

#define dserver_rpc_hooks_memcpy memcpy

#ifdef LINUX_ABI_GUEST_BIG_ENDIAN
// sendmsg() and recvmsg() of an RPC message in the guest's byte order (dserver-rpc-defs.c)
long __dserver_rpc_guest_sendmsg(int socket, const dserver_rpc_hooks_msghdr_t* message, int flags);
long __dserver_rpc_guest_recvmsg(int socket, dserver_rpc_hooks_msghdr_t* message, int flags);
#endif

static long int dserver_rpc_hooks_send_message(int socket, const dserver_rpc_hooks_msghdr_t* message) {
#ifdef LINUX_ABI_GUEST_BIG_ENDIAN
	return __dserver_rpc_guest_sendmsg(socket, message, 0);
#elif defined(__NR_socketcall)
	return LINUX_SOCKETCALL(LINUX_SYS_SENDMSG, socket, message, 0);
#else
	return LINUX_SYSCALL(__NR_sendmsg, socket, message, 0);
#endif
};

// How many times a thread looks for darlingserver's reply without waiting (recvmsg with MSG_DONTWAIT, then
// DSERVER_RPC_SPIN_PAUSES spin-wait hints: under a microsecond a look) before it sleeps in recvmsg(). When the server
// answers within a few microseconds, a thread that is still awake saves its own sleep and wakeup and the server the
// work of waking it. 0: always sleep at once. DARLING_RPC_SPIN=<n> in a program's environment sets it
// (dserver-rpc-defs.c).
#define DSERVER_RPC_SPIN_PAUSES 8
extern int __dserver_rpc_spin;

// Each thread decides for itself whether looking pays off:
// - It looks only when its previous call ended less than DSERVER_RPC_SPIN_GAP_US ago. darlingserver keeps looking for
//   the next call only for a short while after one (20 us by default), so a call that comes later most likely has to
//   wake the server, and the reply comes too late for a spin to save anything.
// - A spin that misses (the thread sleeps for the reply anyway) costs several times what a caught reply saves, so
//   the thread's "debt" grows by DSERVER_RPC_SPIN_MISS_COST for every miss and shrinks by one for every reply caught:
//   the thread keeps looking while at least two thirds of its spins catch the reply. At DSERVER_RPC_SPIN_DEBT_LIMIT
//   it stops looking, and then looks only on every DSERVER_RPC_SPIN_PROBE_EVERY-th call: a reply caught there brings
//   it back under the limit.
// The state is kept per RPC socket, and every thread has a socket of its own; two threads whose sockets share a slot
// share the estimate, which only affects how often they look.
#define DSERVER_RPC_SPIN_SLOTS 256
#define DSERVER_RPC_SPIN_GAP_US 20
#define DSERVER_RPC_SPIN_DEBT_LIMIT 8
#define DSERVER_RPC_SPIN_MISS_COST 2
#define DSERVER_RPC_SPIN_PROBE_EVERY 32

struct dserver_rpc_spin_state {
	unsigned int last_end_us; // when the thread's previous call ended (dserver_rpc_spin_now_us(), wraps around)
	unsigned char debt;
	unsigned char calls_skipped;
};
extern struct dserver_rpc_spin_state __dserver_rpc_spin_states[DSERVER_RPC_SPIN_SLOTS];

// the monotonic clock in microseconds, truncated to 32 bits (dserver-rpc-defs.c)
unsigned int dserver_rpc_spin_now_us(void);

// a hint to the CPU that this is a spin-wait loop (gives a sibling hardware thread most of the core)
static inline void dserver_rpc_spin_hint(void) {
#if defined(__x86_64__) || defined(__i386__)
	__builtin_ia32_pause();
#elif defined(__aarch64__)
	__builtin_arm_yield();
#endif
}

// how many times this call looks for the reply before sleeping
static inline int dserver_rpc_spin_looks(struct dserver_rpc_spin_state* state) {
	const int looks = __dserver_rpc_spin;
	if (looks <= 0) {
		return 0;
	}
	if (dserver_rpc_spin_now_us() - __atomic_load_n(&state->last_end_us, __ATOMIC_RELAXED) >= DSERVER_RPC_SPIN_GAP_US) {
		return 0;
	}
	if (__atomic_load_n(&state->debt, __ATOMIC_RELAXED) < DSERVER_RPC_SPIN_DEBT_LIMIT) {
		return looks;
	}
	const unsigned char skipped = __atomic_load_n(&state->calls_skipped, __ATOMIC_RELAXED) + 1;
	if (skipped < DSERVER_RPC_SPIN_PROBE_EVERY) {
		__atomic_store_n(&state->calls_skipped, skipped, __ATOMIC_RELAXED);
		return 0;
	}
	__atomic_store_n(&state->calls_skipped, 0, __ATOMIC_RELAXED);
	return looks;
}

static inline void dserver_rpc_spin_record(struct dserver_rpc_spin_state* state, int caught) {
	unsigned char debt = __atomic_load_n(&state->debt, __ATOMIC_RELAXED);
	if (caught) {
		debt = (debt > 0) ? debt - 1 : 0;
	} else {
		debt = (debt + DSERVER_RPC_SPIN_MISS_COST < DSERVER_RPC_SPIN_DEBT_LIMIT) ?
			debt + DSERVER_RPC_SPIN_MISS_COST : DSERVER_RPC_SPIN_DEBT_LIMIT;
	}
	__atomic_store_n(&state->debt, debt, __ATOMIC_RELAXED);
}

static long int dserver_rpc_hooks_receive_message(int socket, dserver_rpc_hooks_msghdr_t* out_message) {
	long int ret = 0;
	// recvmsg() shrinks msg_controllen to the size of the control data it received. after an S2C call, restore it
	// for the next message, or a descriptor that comes with it (an S2C mmap after an S2C munmap) would be dropped.
	__typeof__(out_message->msg_controllen) controllen = out_message->msg_controllen;
	struct dserver_rpc_spin_state* spin_state = &__dserver_rpc_spin_states[(unsigned int)socket % DSERVER_RPC_SPIN_SLOTS];
	const int looks = dserver_rpc_spin_looks(spin_state);

retry:
	for (int spin = looks; ; spin--) {
		out_message->msg_controllen = controllen;
		const int flags = (spin > 0) ? LINUX_MSG_DONTWAIT : 0;
#ifdef LINUX_ABI_GUEST_BIG_ENDIAN
		ret = __dserver_rpc_guest_recvmsg(socket, out_message, flags);
#elif defined(__NR_socketcall)
		ret = LINUX_SOCKETCALL(LINUX_SYS_RECVMSG, socket, out_message, flags);
#else
		ret = LINUX_SYSCALL(__NR_recvmsg, socket, out_message, flags);
#endif
		if (spin > 0 && ret >= 0) {
			// caught while looking
			dserver_rpc_spin_record(spin_state, 1);
			break;
		}
		if (spin <= 0) {
			if (looks > 0 && ret >= 0) {
				// looked, then slept for it
				dserver_rpc_spin_record(spin_state, 0);
			}
			break;
		}
		if (ret != -LINUX_EAGAIN) {
			break;
		}
		for (int pause = 0; pause < DSERVER_RPC_SPIN_PAUSES; pause++) {
			dserver_rpc_spin_hint();
		}
	}
	if (__dserver_rpc_spin > 0) {
		__atomic_store_n(&spin_state->last_end_us, dserver_rpc_spin_now_us(), __ATOMIC_RELAXED);
	}
	if (ret < 0) {
		return ret;
	}

	if (ret >= sizeof(dserver_s2c_callhdr_t)) {
		dserver_s2c_callhdr_t* callhdr = out_message->msg_iov->iov_base;

		if (callhdr->call_number == DSERVER_S2C_CALL_NUMBER_WITHOUT_SEQUENCE) {
			__simple_printf("darlingserver is older than libsystem_kernel; install both from the same build\n");
			__simple_abort();
		}

		if (callhdr->call_number == DSERVER_S2C_CALL_NUMBER) {
			// this is an S2C call
			// handle it
			switch (callhdr->s2c_number) {
				case dserver_s2c_msgnum_mmap: {
					dserver_s2c_call_mmap_t* mmap_call = out_message->msg_iov->iov_base;
					uint64_t call_ret;
					dserver_s2c_reply_mmap_t reply = {
						.header.call_number = DSERVER_S2C_CALL_NUMBER,
						.header.pid = dserver_rpc_hooks_get_pid(),
						.header.tid = dserver_rpc_hooks_get_tid(),
						.header.architecture = dserver_rpc_hooks_get_architecture(),
						.header.s2c_number = dserver_s2c_msgnum_mmap,
						.header.sequence = callhdr->sequence,
						.address = 0,
						.errno_result = 0,
					};

					if (mmap_call->fd == 0) {
						dserver_rpc_hooks_cmsghdr_t* reply_cmsg = DSERVER_RPC_HOOKS_CMSG_FIRSTHDR(out_message);
						if (!reply_cmsg || reply_cmsg->cmsg_level != DSERVER_RPC_HOOKS_SOL_SOCKET || reply_cmsg->cmsg_type != DSERVER_RPC_HOOKS_SCM_RIGHTS || reply_cmsg->cmsg_len != DSERVER_RPC_HOOKS_CMSG_LEN(sizeof(int))) {
							__simple_printf("Bad S2C call: no FD, but expected one");
							__simple_abort();
						}
						int received_fd;
						dserver_rpc_hooks_memcpy(&received_fd, DSERVER_RPC_HOOKS_CMSG_DATA(reply_cmsg), sizeof(int));
						mmap_call->fd = received_fd;
					} else if (mmap_call->fd != -1) {
						__simple_printf("Bad S2C call: invalid FD number");
						__simple_abort();
					}

					// the server records a shared file mapping it makes as shared memory of the process (mman.h)
					if (mmap_call->fd >= 0 && (mmap_call->flags & LINUX_MAP_SHARED))
						__darling_note_shared_memory();

					// through uintptr_t: GCC sign-extends a 32-bit pointer converted to a 64-bit integer (ppc), and the server
					// would write to the wrong address
#ifdef __NR_mmap2
					call_ret = (uintptr_t)LINUX_SYSCALL(__NR_mmap2, mmap_call->address, mmap_call->length, mmap_call->protection, mmap_call->flags, mmap_call->fd, mmap_call->offset / 4096);
#else
					call_ret = (uintptr_t)LINUX_SYSCALL(__NR_mmap, mmap_call->address, mmap_call->length, mmap_call->protection, mmap_call->flags, mmap_call->fd, mmap_call->offset);
#endif

					if (mmap_call->fd >= 0) {
						close_internal(mmap_call->fd);
					}

					if ((unsigned long)call_ret > (unsigned long)-4096) {
						// this is actually an errno
						reply.errno_result = -(int)call_ret;
						reply.address = (uint64_t)-1;
					} else {
						reply.address = call_ret;
					}

#ifdef __NR_socketcall
					ret = LINUX_SOCKETCALL(LINUX_SYS_SENDTO, socket, &reply, sizeof(reply), 0, dserver_rpc_hooks_get_server_address(), dserver_rpc_hooks_get_server_address_length());
#else
					ret = LINUX_SYSCALL(__NR_sendto, socket, &reply, sizeof(reply), 0, dserver_rpc_hooks_get_server_address(), dserver_rpc_hooks_get_server_address_length());
#endif
					if (ret < 0) {
						return ret;
					}
				} break;

				case dserver_s2c_msgnum_munmap: {
					dserver_s2c_call_munmap_t* munmap_call = out_message->msg_iov->iov_base;
					int call_ret;
					dserver_s2c_reply_munmap_t reply = {
						.header.call_number = DSERVER_S2C_CALL_NUMBER,
						.header.pid = dserver_rpc_hooks_get_pid(),
						.header.tid = dserver_rpc_hooks_get_tid(),
						.header.architecture = dserver_rpc_hooks_get_architecture(),
						.header.s2c_number = dserver_s2c_msgnum_munmap,
						.header.sequence = callhdr->sequence,
						.return_value = 0,
						.errno_result = 0,
					};

					call_ret = LINUX_SYSCALL2(__NR_munmap, munmap_call->address, munmap_call->length);

					if (call_ret < 0) {
						reply.return_value = -1;
						reply.errno_result = -call_ret;
					} else {
						reply.return_value = call_ret;
					}

#ifdef __NR_socketcall
					ret = LINUX_SOCKETCALL(LINUX_SYS_SENDTO, socket, &reply, sizeof(reply), 0, dserver_rpc_hooks_get_server_address(), dserver_rpc_hooks_get_server_address_length());
#else
					ret = LINUX_SYSCALL(__NR_sendto, socket, &reply, sizeof(reply), 0, dserver_rpc_hooks_get_server_address(), dserver_rpc_hooks_get_server_address_length());
#endif
					if (ret < 0) {
						return ret;
					}
				} break;

				case dserver_s2c_msgnum_mprotect: {
					dserver_s2c_call_mprotect_t* mprotect_call = out_message->msg_iov->iov_base;
					int call_ret;
					dserver_s2c_reply_mprotect_t reply = {
						.header.call_number = DSERVER_S2C_CALL_NUMBER,
						.header.pid = dserver_rpc_hooks_get_pid(),
						.header.tid = dserver_rpc_hooks_get_tid(),
						.header.architecture = dserver_rpc_hooks_get_architecture(),
						.header.s2c_number = dserver_s2c_msgnum_mprotect,
						.header.sequence = callhdr->sequence,
						.return_value = 0,
						.errno_result = 0,
					};

					call_ret = LINUX_SYSCALL3(__NR_mprotect, mprotect_call->address, mprotect_call->length, mprotect_call->protection);

					if (call_ret < 0) {
						reply.return_value = -1;
						reply.errno_result = -call_ret;
					} else {
						reply.return_value = call_ret;
					}

#ifdef __NR_socketcall
					ret = LINUX_SOCKETCALL(LINUX_SYS_SENDTO, socket, &reply, sizeof(reply), 0, dserver_rpc_hooks_get_server_address(), dserver_rpc_hooks_get_server_address_length());
#else
					ret = LINUX_SYSCALL(__NR_sendto, socket, &reply, sizeof(reply), 0, dserver_rpc_hooks_get_server_address(), dserver_rpc_hooks_get_server_address_length());
#endif
					if (ret < 0) {
						return ret;
					}
				} break;

				case dserver_s2c_msgnum_msync: {
					dserver_s2c_call_msync_t* msync_call = out_message->msg_iov->iov_base;
					int call_ret;
					dserver_s2c_reply_msync_t reply = {
						.header.call_number = DSERVER_S2C_CALL_NUMBER,
						.header.pid = dserver_rpc_hooks_get_pid(),
						.header.tid = dserver_rpc_hooks_get_tid(),
						.header.architecture = dserver_rpc_hooks_get_architecture(),
						.header.s2c_number = dserver_s2c_msgnum_msync,
						.header.sequence = callhdr->sequence,
						.return_value = 0,
						.errno_result = 0,
					};

					call_ret = LINUX_SYSCALL3(__NR_msync, msync_call->address, msync_call->size, msync_call->sync_flags);

					if (call_ret < 0) {
						reply.return_value = -1;
						reply.errno_result = -call_ret;
					} else {
						reply.return_value = call_ret;
					}

#ifdef __NR_socketcall
					ret = LINUX_SOCKETCALL(LINUX_SYS_SENDTO, socket, &reply, sizeof(reply), 0, dserver_rpc_hooks_get_server_address(), dserver_rpc_hooks_get_server_address_length());
#else
					ret = LINUX_SYSCALL(__NR_sendto, socket, &reply, sizeof(reply), 0, dserver_rpc_hooks_get_server_address(), dserver_rpc_hooks_get_server_address_length());
#endif
					if (ret < 0) {
						return ret;
					}
				} break;

				default:
					__simple_printf("Invalid S2C call number: %d", callhdr->s2c_number);
					__simple_abort();
			}

			// go back and wait for another message
			// we'll stop once we receive a normal message (i.e. not an S2C call)
			goto retry;
		}
	}

	return ret;
};

#define dserver_rpc_hooks_get_bad_message_status() (-LINUX_EBADMSG)

#define dserver_rpc_hooks_get_communication_error_status() (-LINUX_ECOMM)

#define dserver_rpc_hooks_get_broken_pipe_status() (-LINUX_EPIPE)

#define dserver_rpc_hooks_close_fd(fd) ((int)LINUX_SYSCALL1(__NR_close, fd))

#define dserver_rpc_hooks_get_socket mach_driver_get_fd

__attribute__((format(printf, 1, 2)))
void __dserver_rpc_hooks_printf(const char* format, ...);
#define dserver_rpc_hooks_printf __dserver_rpc_hooks_printf

// The mask is saved and restored in Linux form: a round trip through a BSD
// sigset_t would drop the real-time signals (and Linux-only ones) that were
// blocked before the call, unblocking them afterwards.
#define dserver_rpc_hooks_atomic_save_t linux_sigset_t

static void dserver_rpc_hooks_atomic_begin(dserver_rpc_hooks_atomic_save_t* atomic_save) {
	// block standard unix signals (not real-time signals, though)
	linux_sigset_t set = 0x7fffffff;
	LINUX_SYSCALL(__NR_rt_sigprocmask, 0 /* LINUX_SIG_BLOCK */, &set, atomic_save, sizeof(linux_sigset_t));
};

static void dserver_rpc_hooks_atomic_end(dserver_rpc_hooks_atomic_save_t* atomic_save) {
	LINUX_SYSCALL(__NR_rt_sigprocmask, 2 /* LINUX_SIG_SETMASK */, atomic_save, NULL, sizeof(linux_sigset_t));
};

#define dserver_rpc_hooks_get_interrupt_status() (-LINUX_EINTR)

extern void __dserver_rpc_hooks_push_reply(int socket, const dserver_rpc_hooks_msghdr_t* reply, size_t size);
#define dserver_rpc_hooks_push_reply __dserver_rpc_hooks_push_reply
