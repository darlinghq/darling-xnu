// Copyright (C) 2026 Lubos Dolezel
#include <darling/emulation/common/base.h>
#include <darling/emulation/linux_premigration/linux-syscalls/linux.h>

#ifdef LINUX_ABI_GUEST_BIG_ENDIAN

#define LINUX_EINTR 4

#define LINUX_FUTEX_OP_MASK 0x7f // without FUTEX_PRIVATE_FLAG and FUTEX_CLOCK_REALTIME
#define LINUX_FUTEX_WAIT 0
#define LINUX_FUTEX_CMP_REQUEUE 4
#define LINUX_FUTEX_WAIT_BITSET 9

#define LINUX_TIMER_ABSTIME 1

// Structures that hold only 32-bit words in the kernel's (i386) layout, in words: struct rusage (two timevals and 14
// longs), struct timex and the siginfo of waitid
#define LINUX_RUSAGE_WORDS 18
#define LINUX_TIMEX_WORDS 32
#define LINUX_SIGINFO_WORDS 32

// socketcall()'s call numbers
#define SOCKETCALL_ACCEPT 5
#define SOCKETCALL_GETSOCKNAME 6
#define SOCKETCALL_GETPEERNAME 7
#define SOCKETCALL_RECVFROM 12
#define SOCKETCALL_SETSOCKOPT 14
#define SOCKETCALL_GETSOCKOPT 15
#define SOCKETCALL_ACCEPT4 18

// The longest option value converted on its way to the kernel
#define SOCKOPT_WORDS_MAX 16

// ioctl() requests whose argument points to one int (the terminal, pseudo-terminal, modem and descriptor ones that the
// ioctl emulation passes on)
#define LINUX_TIOCGPGRP 0x540f
#define LINUX_TIOCSPGRP 0x5410
#define LINUX_TIOCOUTQ 0x5411
#define LINUX_TIOCMGET 0x5415
#define LINUX_TIOCMBIS 0x5416
#define LINUX_TIOCMBIC 0x5417
#define LINUX_TIOCMSET 0x5418
#define LINUX_FIONREAD 0x541b
#define LINUX_TIOCPKT 0x5420
#define LINUX_FIONBIO 0x5421
#define LINUX_TIOCSETD 0x5423
#define LINUX_TIOCGETD 0x5424
#define LINUX_TIOCGPTN 0x80045430u
#define LINUX_TIOCSPTLCK 0x40045431u
#define LINUX_FIOASYNC 0x5452
#define LINUX_FIOSETOWN 0x8901
#define LINUX_FIOGETOWN 0x8903
// and to a struct winsize (four unsigned shorts)
#define LINUX_TIOCGWINSZ 0x5413
#define LINUX_TIOCSWINSZ 0x5414

// What the kernel reads, copied in its byte order
struct scratch
{
	unsigned int timespec[2];
	unsigned long long sigset;
	unsigned int sigmask_arg[2];
	struct linux_socketcall_args socketcall;
	unsigned int sockopt[SOCKOPT_WORDS_MAX];
};

// Whether the value of a Linux socket option is made of 32-bit integers in the host's byte order: an int, or a
// struct of them (linger, ucred). Options whose value holds addresses (in network byte order), names or other
// structures are passed as they are, as are SO_RCVTIMEO and SO_SNDTIMEO, whose callers use the Linux struct timeval.
static int sockopt_is_words(long level, long name)
{
	switch (level)
	{
		case 1: // SOL_SOCKET
			return (name >= 1 && name <= 19) || name == 29 || name == 30 || name == 32 || name == 33 || name == 38 || name == 39;
		case 0: // IPPROTO_IP: TOS to BIND_ADDRESS_NO_PORT without OPTIONS (4), PKTOPTIONS (9) and the IPsec and XFRM
			// policies (16, 17), MULTICAST_TTL, MULTICAST_LOOP, MULTICAST_ALL
			return (name >= 1 && name <= 24 && name != 4 && name != 9 && name != 16 && name != 17)
				|| name == 33 || name == 34 || name == 49;
		case 6: // IPPROTO_TCP: NODELAY to WINDOW_CLAMP, QUICKACK, USER_TIMEOUT (TCP_INFO and the like are structures)
			return (name >= 1 && name <= 10) || name == 12 || name == 18;
		case 41: // IPPROTO_IPV6: the flags of RFC 2292, CHECKSUM, HOPLIMIT, UNICAST_HOPS to MULTICAST_LOOP, ROUTER_ALERT to
			// V6ONLY, the RECV* flags, DONTFRAG, RECVTCLASS, TCLASS
			return (name >= 2 && name <= 5) || name == 7 || name == 8 || (name >= 16 && name <= 19) || (name >= 22 && name <= 26)
				|| name == 49 || name == 51 || name == 53 || name == 56 || name == 58 || name == 60 || name == 62
				|| name == 66 || name == 67;
	}
	return 0;
}

// The socklen_t that a socket call reads and writes through a pointer, or NULL
static unsigned int* socketcall_length(long call, const struct linux_socketcall_args* args)
{
	switch (call)
	{
		case SOCKETCALL_ACCEPT:
		case SOCKETCALL_ACCEPT4:
		case SOCKETCALL_GETSOCKNAME:
		case SOCKETCALL_GETPEERNAME:
			return (unsigned int*) args->args[2];
		case SOCKETCALL_RECVFROM:
			return (unsigned int*) args->args[5];
		case SOCKETCALL_GETSOCKOPT:
			return (unsigned int*) args->args[4];
	}
	return 0;
}

// The arguments of socketcall() (the call and its argument array): the length the kernel reads is converted in place
// (and back afterwards), and an option value is copied to the scratch area converted
static void socketcall_in(long call, long* args, struct scratch* scratch)
{
	const struct linux_socketcall_args* a = (const struct linux_socketcall_args*) *args;
	unsigned int* length = socketcall_length(call, a);
	if (length != 0)
		*length = linux_le32(*length);

	if (call == SOCKETCALL_SETSOCKOPT && a->args[3] != 0 && sockopt_is_words(a->args[1], a->args[2])
			&& (unsigned long) a->args[4] <= sizeof(scratch->sockopt))
	{
		unsigned long size = (unsigned long) a->args[4];
		__builtin_memcpy(scratch->sockopt, (const void*) a->args[3], size);
		linux_le32_array(scratch->sockopt, size / sizeof(unsigned int));
		scratch->socketcall = *a;
		scratch->socketcall.args[3] = (long) scratch->sockopt;
		*args = (long) &scratch->socketcall;
	}
}

static void socketcall_out(long call, long args, long ret)
{
	const struct linux_socketcall_args* a = (const struct linux_socketcall_args*) args;
	unsigned int* length = socketcall_length(call, a);
	if (length != 0)
		*length = linux_le32(*length);

	if (call == SOCKETCALL_GETSOCKOPT && ret == 0 && a->args[3] != 0 && length != 0 && sockopt_is_words(a->args[1], a->args[2]))
		linux_le32_array((void*) a->args[3], *length / sizeof(unsigned int));
}

// A struct timespec of the guest (two longs, as in the i386 kernel's 32-bit timespec): copied to the scratch
// area for the kernel to read
static long timespec_in(long ts, struct scratch* scratch)
{
	if (ts == 0)
		return 0;
	const long* words = (const long*) ts;
	scratch->timespec[0] = linux_le32(words[0]);
	scratch->timespec[1] = linux_le32(words[1]);
	return (long) scratch->timespec;
}

// The time that is left, which the kernel wrote to the scratch area, back to the guest's timespec
static void timespec_out(long ts, const struct scratch* scratch)
{
	if (ts == 0)
		return;
	long* words = (long*) ts;
	words[0] = linux_le32(scratch->timespec[0]);
	words[1] = linux_le32(scratch->timespec[1]);
}

// A signal mask of the guest (a 64-bit integer) that the kernel reads, copied to the scratch area in its byte order:
// *mask, if it points to a mask of the size that the call is given
static void sigset_in(long* mask, long size, struct scratch* scratch)
{
	if (*mask != 0 && size == sizeof(unsigned long long))
	{
		scratch->sigset = linux_le64(*(const unsigned long long*) *mask);
		*mask = (long) &scratch->sigset;
	}
}

static void words_out(long p, unsigned long n)
{
	if (p != 0)
		linux_le32_array((void*) p, n);
}

// The struct pollfd array of poll() and ppoll() (an int and two shorts each), which the kernel reads and writes:
// converted in place before the call and back after it
static void pollfds_convert(long fds, unsigned long count)
{
	if (fds == 0)
		return;
	unsigned char* entry = (unsigned char*) fds;
	for (unsigned long i = 0; i < count; i++, entry += 8)
	{
		unsigned int* fd = (unsigned int*) entry;
		unsigned short* events = (unsigned short*) (entry + 4);
		*fd = linux_le32(*fd);
		events[0] = linux_le16(events[0]);
		events[1] = linux_le16(events[1]);
	}
}

// The three descriptor sets of select() (nfds bits each, in 32-bit words), which the kernel reads and writes:
// converted in place before the call and back after it
static void fdsets_convert(long nfds, long rfds, long wfds, long efds)
{
	unsigned long words = nfds > 0 ? ((unsigned long) nfds + 31) / 32 : 0;
	if (rfds != 0)
		linux_le32_array((void*) rfds, words);
	if (wfds != 0)
		linux_le32_array((void*) wfds, words);
	if (efds != 0)
		linux_le32_array((void*) efds, words);
}

// The argument of an ioctl() request that the kernel reads or writes as integers, converted in place (in both
// directions)
static void ioctl_convert(long request, long arg)
{
	if (arg == 0)
		return;
	switch ((unsigned int) request)
	{
		case LINUX_TIOCGPGRP:
		case LINUX_TIOCSPGRP:
		case LINUX_TIOCOUTQ:
		case LINUX_TIOCMGET:
		case LINUX_TIOCMBIS:
		case LINUX_TIOCMBIC:
		case LINUX_TIOCMSET:
		case LINUX_TIOCPKT:
		case LINUX_TIOCSETD:
		case LINUX_TIOCGETD:
		case LINUX_TIOCGPTN:
		case LINUX_TIOCSPTLCK:
		case LINUX_FIONREAD:
		case LINUX_FIONBIO:
		case LINUX_FIOASYNC:
		case LINUX_FIOSETOWN:
		case LINUX_FIOGETOWN:
			linux_le32_array((void*) arg, 1);
			break;
		case LINUX_TIOCGWINSZ:
		case LINUX_TIOCSWINSZ:
		{
			unsigned short* size = (unsigned short*) arg;
			for (int i = 0; i < 4; i++)
				size[i] = linux_le16(size[i]);
			break;
		}
	}
}

static void convert_args(int nr, long* a1, long* a2, long* a3, long* a4, long* a5, long* a6, struct scratch* scratch)
{
	switch (nr)
	{
		case __NR_pselect6:
			fdsets_convert(*a1, *a2, *a3, *a4);
			*a5 = timespec_in(*a5, scratch);
			if (*a6 != 0)
			{
				// {pointer to the signal mask, its size}: two words of the kernel's byte order
				const long* arg = (const long*) *a6;
				if (arg[0] != 0 && arg[1] == sizeof(unsigned long long))
				{
					scratch->sigset = linux_le64(*(const unsigned long long*) arg[0]);
					scratch->sigmask_arg[0] = linux_le32((unsigned int) &scratch->sigset);
					scratch->sigmask_arg[1] = linux_le32(sizeof(unsigned long long));
					*a6 = (long) scratch->sigmask_arg;
				}
			}
			break;
		case __NR_poll:
			pollfds_convert(*a1, *a2);
			break;
		case __NR_ppoll:
			pollfds_convert(*a1, *a2);
			*a3 = timespec_in(*a3, scratch);
			if (*a4 != 0 && *a5 == sizeof(unsigned long long))
			{
				scratch->sigset = linux_le64(*(const unsigned long long*) *a4);
				*a4 = (long) &scratch->sigset;
			}
			break;
		case __NR_ioctl:
			ioctl_convert(*a2, *a3);
			break;
		case __NR_futex:
			// The calls that wait compare the futex word with a value: the word is in the guest's byte order, so the
			// value is given in the order the host reads the word in
			switch (*a2 & LINUX_FUTEX_OP_MASK)
			{
				case LINUX_FUTEX_WAIT:
				case LINUX_FUTEX_WAIT_BITSET:
					*a3 = linux_le32(*a3);
					*a4 = timespec_in(*a4, scratch);
					break;
				case LINUX_FUTEX_CMP_REQUEUE:
					*a6 = linux_le32(*a6);
					break;
			}
			break;
		case __NR_nanosleep:
			*a1 = timespec_in(*a1, scratch);
			break;
		case __NR_clock_nanosleep:
			*a3 = timespec_in(*a3, scratch);
			break;
		case __NR_socketcall:
			socketcall_in(*a1, a2, scratch);
			break;
		case __NR_prlimit64:
			// the new limits (two 64-bit values) are read, the old ones written
			if (*a3 != 0)
				linux_le64_array((void*) *a3, 2);
			break;
		case __NR_sendfile:
			// the file offset the kernel reads and advances (a long, as in the i386 kernel)
			words_out(*a3, 1);
			break;
		case __NR_sendfile64:
			// the same, as a 64-bit value
			if (*a3 != 0)
				linux_le64_array((void*) *a3, 1);
			break;
		case __NR_rt_sigsuspend:
			sigset_in(a1, *a2, scratch);
			break;
		case __NR_rt_sigtimedwait:
			sigset_in(a1, *a4, scratch);
			*a3 = timespec_in(*a3, scratch);
			break;
		case __NR_signalfd:
		case __NR_signalfd4:
			sigset_in(a2, *a3, scratch);
			break;
		case __NR_epoll_pwait:
			sigset_in(a5, *a6, scratch);
			break;
		case __NR_adjtimex:
			// struct timex of the i386 kernel: 32 words, read and written
			words_out(*a1, LINUX_TIMEX_WORDS);
			break;
		case __NR_rt_sigprocmask:
			if (*a2 != 0 && *a4 == sizeof(unsigned long long))
			{
				scratch->sigset = linux_le64(*(const unsigned long long*) *a2);
				*a2 = (long) &scratch->sigset;
			}
			break;
	}
}

static void convert_results(int nr, long ret, long a1, long a2, long a3, long a4, long a5, const struct scratch* scratch)
{
	switch (nr)
	{
		case __NR_poll:
			pollfds_convert(a1, a2);
			break;
		case __NR_ppoll:
			pollfds_convert(a1, a2);
			timespec_out(a3, scratch);
			break;
		case __NR_ioctl:
			ioctl_convert(a2, a3);
			break;
		case __NR_pselect6:
			fdsets_convert(a1, a2, a3, a4);
			timespec_out(a5, scratch);
			break;
		case __NR_clock_gettime:
		case __NR_clock_getres:
			if (ret == 0)
				words_out(a2, 2);
			break;
		case __NR_nanosleep:
			if (ret == -LINUX_EINTR)
				words_out(a2, 2);
			break;
		case __NR_clock_nanosleep:
			if (ret == -LINUX_EINTR && !(a2 & LINUX_TIMER_ABSTIME))
				words_out(a4, 2);
			break;
		case __NR_pipe:
		case __NR_pipe2:
			if (ret == 0)
				words_out(a1, 2);
			break;
		case __NR_socketcall:
			socketcall_out(a1, a2, ret);
			break;
		case __NR_wait4:
			// the status of the child that was waited for, and its resource usage
			if (ret > 0)
			{
				words_out(a2, 1);
				words_out(a4, LINUX_RUSAGE_WORDS);
			}
			break;
		case __NR_getrusage:
			if (ret == 0)
				words_out(a2, LINUX_RUSAGE_WORDS);
			break;
		case __NR_waitid:
			// the siginfo of the child (all of its fields are 32-bit words)
			if (ret == 0)
				words_out(a3, LINUX_SIGINFO_WORDS);
			break;
		case __NR_prlimit64:
			if (a3 != 0)
				linux_le64_array((void*) a3, 2);
			if (ret == 0 && a4 != 0)
				linux_le64_array((void*) a4, 2);
			break;
		case __NR_adjtimex:
			words_out(a1, LINUX_TIMEX_WORDS);
			break;
		case __NR_sendfile:
			words_out(a3, 1);
			break;
		case __NR_sendfile64:
			if (a3 != 0)
				linux_le64_array((void*) a3, 1);
			break;
		case __NR_rt_sigpending:
			if (ret == 0 && a1 != 0 && a2 == sizeof(unsigned long long))
				*(unsigned long long*) a1 = linux_le64(*(unsigned long long*) a1);
			break;
		case __NR_rt_sigprocmask:
			if (ret == 0 && a3 != 0 && a4 == sizeof(unsigned long long))
				*(unsigned long long*) a3 = linux_le64(*(unsigned long long*) a3);
			break;
	}
}

long linux_abi_call(linux_abi_syscall_fn fn, long a1, long a2, long a3, long a4, long a5, long a6, int nr)
{
	struct scratch scratch;
	const long out1 = a1, out2 = a2, out3 = a3, out4 = a4, out5 = a5;

	convert_args(nr, &a1, &a2, &a3, &a4, &a5, &a6, &scratch);
	long ret = fn(a1, a2, a3, a4, a5, a6, nr);
	convert_results(nr, ret, out1, out2, out3, out4, out5, &scratch);
	return ret;
}

long linux_syscall(long a1, long a2, long a3, long a4, long a5, long a6, int nr)
{
	return linux_abi_call(linux_syscall_direct, a1, a2, a3, a4, a5, a6, nr);
}

#endif
