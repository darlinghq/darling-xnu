#include <darling/emulation/xnu_syscall/bsd/helper/network/sockopt_extra.h>

#include <stddef.h>
#include <stdint.h>
#include <netinet/tcp.h>
#include <sys/errno.h>

#include <darling/emulation/common/base.h>
#include <darling/emulation/common/linux_abi.h>
#include <darling/emulation/conversion/errno.h>
#include <darling/emulation/linux_premigration/linux-syscalls/linux.h>

extern void* memcpy(void* dest, const void* src, __SIZE_TYPE__ n);
extern void* memset(void* dest, int c, __SIZE_TYPE__ n);

#define EXTRA_FDS 8192

#define L_SOL_SOCKET 1
#define L_SO_DOMAIN 39
#define L_AF_INET 2
#define L_AF_INET6 10
#define L_IP_PKTINFO 8
#define L_IP_MTU_DISCOVER 10
#define L_IP_PMTUDISC_WANT 1
#define L_IP_PMTUDISC_DO 2
#define L_IP_PMTUDISC_PROBE 3
#define L_IPPROTO_IPV6 41
#define L_IPV6_DONTFRAG 62
#define L_SO_PROTOCOL 38
#define L_IPPROTO_TCP 6
#define L_TCP_INFO 11
#define L_TIOCOUTQ 0x5411
#define L_SYS_GETSOCKOPT 15
#define L_SYS_SETSOCKOPT 14

static long l_getsockopt(int fd, int level, int name, void* value, unsigned int* len)
{
#ifdef __NR_socketcall
	return LINUX_SOCKETCALL(L_SYS_GETSOCKOPT, fd, level, name, (long)value, (long)len, 0);
#else
	return LINUX_SYSCALL(__NR_getsockopt, fd, level, name, value, len);
#endif
}

static long l_setsockopt(int fd, int level, int name, const void* value, unsigned int len)
{
#ifdef __NR_socketcall
	return LINUX_SOCKETCALL(L_SYS_SETSOCKOPT, fd, level, name, (long)value, len, 0);
#else
	return LINUX_SYSCALL(__NR_setsockopt, fd, level, name, value, len);
#endif
}

static int l_domain(int fd)
{
	int domain = 0;
	unsigned int len = sizeof(domain);
	return l_getsockopt(fd, L_SOL_SOCKET, L_SO_DOMAIN, &domain, &len) < 0 ? -1 : domain;
}

// Traffic class options (<sys/socket.h>): SO_TRAFFIC_CLASS takes one of the SO_TC_* classes 0, 100, ..., 900, or
// SO_TC_NET_SERVICE_OFFSET (10000) plus a network service type 0..8 (which sets the class that service type maps
// to); SO_NET_SERVICE_TYPE takes the service type itself, 0..8. Anything else is EINVAL. SO_RECV_TRAFFIC_CLASS is
// a flag. Linux has no option with the same scale, so the values are kept per descriptor and read back from there.
// The class for each service type was observed on macOS 26.7.3 (black-box, tier 2); the documented names are
// NET_SERVICE_TYPE_BE 0, BK 1, SIG 2, VI 3, VO 4, RV 5, AV 6, OAM 7, RD 8.
#define SO_TC_NET_SERVICE_OFFSET 10000
#define NET_SERVICE_TYPE_RD 8
static short tc_class[EXTRA_FDS];
static signed char tc_svc[EXTRA_FDS];
static unsigned char tc_recv[EXTRA_FDS / 8];
static unsigned char tc_svc_set[EXTRA_FDS / 8];
static const short tc_by_svc[NET_SERVICE_TYPE_RD + 1] = { 0, 200, 700, 700, 800, 600, 500, 400, 300 };

static int tc_sock(int fd)
{
	return l_domain(fd) < 0 ? -ENOTSOCK : 0;
}

long sockopt_extra_set_tc(int fd, int optname, const void* optval, int optlen)
{
	int r = tc_sock(fd);
	if (r < 0)
		return r;
	if (optval == NULL || optlen < (int)sizeof(int))
		return -EINVAL;
	int v = *(const int*) optval;
	if (fd < 0 || fd >= EXTRA_FDS)
		return 0;
	if (optname == BSD_SO_RECV_TRAFFIC_CLASS)
	{
		if (v) tc_recv[fd / 8] |= (unsigned char)(1 << (fd % 8));
		else tc_recv[fd / 8] &= (unsigned char)~(1 << (fd % 8));
		return 0;
	}

	int svc = -1;
	if (optname == BSD_SO_NET_SERVICE_TYPE)
		svc = v;
	else if (v >= SO_TC_NET_SERVICE_OFFSET)
		svc = v - SO_TC_NET_SERVICE_OFFSET;
	if (svc >= 0 || optname == BSD_SO_NET_SERVICE_TYPE)
	{
		if (svc < 0 || svc > NET_SERVICE_TYPE_RD)
			return -EINVAL;
		tc_class[fd] = tc_by_svc[svc];
		tc_svc[fd] = (signed char)svc;
		tc_svc_set[fd / 8] |= (unsigned char)(1 << (fd % 8));
		return 0;
	}

	// SO_TC_BE (0) .. SO_TC_CTL (900) in steps of 100; observed on macOS 26.7.3: 250, -1 and 1000 are EINVAL
	if (v < 0 || v > 900 || v % 100 != 0)
		return -EINVAL;
	tc_class[fd] = (short) v;
	tc_svc_set[fd / 8] &= (unsigned char)~(1 << (fd % 8));
	return 0;
}

static long tc_option_value(long v, void* optval, int* optlen)
{
	if (optlen == NULL)
		return -EFAULT;
	if (optval == NULL)
	{
		*optlen = 0;
		return 0;
	}
	int n = *optlen < (int)sizeof(v) ? *optlen : (int)sizeof(v);
	if (n < 0)
		return -EINVAL;
	for (int i = 0; i < n; i++)
		((char*)optval)[i] = ((char*)&v)[i];
	*optlen = n;
	return 0;
}

long sockopt_extra_get_tc(int fd, int optname, void* optval, int* optlen)
{
	int r = tc_sock(fd);
	if (r < 0)
		return r;
	int v = 0;
	if (fd >= 0 && fd < EXTRA_FDS)
	{
		// QUIRK: SO_RECV_TRAFFIC_CLASS reads back as 0x4000 (not 1) when set. Undocumented; observed on macOS 26.7.3
		// (tier 2). Test: tests/src/libsystem_kernel_socket_options.c (recv traffic class).
		if (optname == BSD_SO_RECV_TRAFFIC_CLASS)
			v = (tc_recv[fd / 8] & (1 << (fd % 8))) ? 0x4000 : 0;
		else if (optname == BSD_SO_NET_SERVICE_TYPE)
			v = (tc_svc_set[fd / 8] & (1 << (fd % 8))) ? tc_svc[fd] : 0;
		else
			v = tc_class[fd];
	}
	return tc_option_value(v, optval, optlen);
}

// Whether the option is set, or a negative error. IPv6 has the same option on Linux. For IPv4, "don't fragment" is
// the path MTU discovery mode that sets DF and refuses what does not fit; XNU has the option on IPv4 sockets only.
static long dontfrag_get(int fd, int level)
{
	int value = 0;
	unsigned int len = sizeof(value);
	long r = l_getsockopt(fd, L_SOL_SOCKET, L_SO_DOMAIN, &value, &len);
	if (r < 0)
		return errno_linux_to_bsd(r);
	if (value != (level == L_IPPROTO_IPV6 ? L_AF_INET6 : L_AF_INET))
		return -EINVAL;

	r = l_getsockopt(fd, level, level == L_IPPROTO_IPV6 ? L_IPV6_DONTFRAG : L_IP_MTU_DISCOVER, &value, &len);
	if (r < 0)
		return errno_linux_to_bsd(r);
	return level == L_IPPROTO_IPV6 ? value != 0 : value == L_IP_PMTUDISC_DO || value == L_IP_PMTUDISC_PROBE;
}

long sockopt_extra_set_dontfrag(int fd, int level, const void* optval, int optlen)
{
	if (optval == NULL && optlen != 0)
		return -EFAULT;
	long was_on = dontfrag_get(fd, level);
	if (was_on < 0)
		return was_on;
	// XNU accepts a longer value for the IPv4 option only
	if (optlen < (int)sizeof(int) || (level == L_IPPROTO_IPV6 && optlen != sizeof(int)))
		return -EINVAL;

	int value = *(const int*)optval != 0;
	if (value == was_on)
		return 0;
	int name = L_IPV6_DONTFRAG;
	if (level != L_IPPROTO_IPV6)
	{
		name = L_IP_MTU_DISCOVER;
		value = value ? L_IP_PMTUDISC_DO : L_IP_PMTUDISC_WANT;
	}
	return errno_linux_to_bsd(l_setsockopt(fd, level, name, &value, sizeof(value)));
}

long sockopt_extra_get_dontfrag(int fd, int level, void* optval, int* optlen)
{
	long on = dontfrag_get(fd, level);
	if (on < 0)
		return on;
	if (optlen == NULL)
		return -EFAULT;
	if (optval == NULL)
	{
		*optlen = 0;
		return 0;
	}
	if (*optlen < 0)
		return -EINVAL;
	// A shorter buffer gets the leading bytes, as for any int option.
	int value = (int)on;
	if (*optlen > (int)sizeof(value))
		*optlen = sizeof(value);
	memcpy(optval, &value, *optlen);
	return 0;
}

// Linux's struct tcp_info (linux/tcp.h, which only ever grows at its end), up to the last field used here
LINUX_ABI_BEGIN
struct l_tcp_info
{
	uint8_t state, ca_state, retransmits, probes, backoff, options, wscales, flags;
	uint32_t rto, ato, snd_mss, rcv_mss;
	uint32_t unacked, sacked, lost, retrans, fackets;
	uint32_t last_data_sent, last_ack_sent, last_data_recv, last_ack_recv;
	uint32_t pmtu, rcv_ssthresh, rtt, rttvar, snd_ssthresh, snd_cwnd, advmss, reordering;
	uint32_t rcv_rtt, rcv_space, total_retrans;
	uint64_t pacing_rate __attribute__((aligned(8))), max_pacing_rate, bytes_acked, bytes_received;
	uint32_t segs_out, segs_in, notsent_bytes, min_rtt, data_segs_in, data_segs_out;
	uint64_t delivery_rate __attribute__((aligned(8))), busy_time, rwnd_limited, sndbuf_limited;
	uint32_t delivered, delivered_ce;
	uint64_t bytes_sent __attribute__((aligned(8))), bytes_retrans;
	uint32_t dsack_dups, reord_seen, rcv_ooopack, snd_wnd, rcv_wnd, rehash;
};
LINUX_ABI_END
_Static_assert(offsetof(struct l_tcp_info, pacing_rate) == 104, "layout of Linux's tcp_info");
_Static_assert(offsetof(struct l_tcp_info, delivery_rate) == 160, "layout of Linux's tcp_info");
_Static_assert(offsetof(struct l_tcp_info, rcv_wnd) == 232, "layout of Linux's tcp_info");

// By Linux's TCP state number (net/tcp_states.h); the values are those of <netinet/tcp_fsm.h>.
static const uint8_t tcp_states[] = { 0, 4 /* ESTABLISHED */, 2 /* SYN_SENT */, 3 /* SYN_RECEIVED */,
	6 /* FIN_WAIT_1 */, 9 /* FIN_WAIT_2 */, 10 /* TIME_WAIT */, 0 /* CLOSED */, 5 /* CLOSE_WAIT */,
	8 /* LAST_ACK */, 1 /* LISTEN */, 7 /* CLOSING */, 3 /* SYN_RECEIVED */ };

#define L_TCPI_OPT_SYN_DATA 32
#define L_TCP_CA_RECOVERY 3
#define L_TCP_CA_LOSS 4
#define L_TCP_INFINITE_SSTHRESH 0x7fffffff
#define BSD_TCP_MAX_SSTHRESH (65535u << 14) // the largest window there is; what XNU starts with

static uint32_t segments_to_bytes(uint32_t segments, uint32_t segment_size)
{
	uint64_t bytes = (uint64_t)segments * segment_size;
	return bytes > UINT32_MAX ? UINT32_MAX : (uint32_t)bytes;
}

static long get_socket_int(int fd, int optname)
{
	int value = 0;
	unsigned int len = sizeof(value);
	const long r = l_getsockopt(fd, L_SOL_SOCKET, optname, &value, &len);
	return r < 0 ? errno_linux_to_bsd(r) : value;
}

// What macOS says to a TCP option on a socket of this domain (SO_DOMAIN's value or an error): 0 if it is TCP
static long check_tcp_socket(int fd, long domain)
{
	if (domain < 0)
		return domain;
	if (domain != L_AF_INET && domain != L_AF_INET6)
		return -EOPNOTSUPP;
	const long protocol = get_socket_int(fd, L_SO_PROTOCOL);
	if (protocol < 0)
		return protocol;
	return protocol == L_IPPROTO_TCP ? 0 : -EINVAL;
}

long sockopt_extra_set_tcp_connection_info(int fd, const void* optval, int optlen)
{
	if (optval == NULL && optlen != 0)
		return -EFAULT; // comes first on macOS, even for a bad descriptor
	const long r = check_tcp_socket(fd, get_socket_int(fd, L_SO_DOMAIN));
	return r < 0 ? r : -ENOPROTOOPT;
}

// Fields Linux has no counterpart for stay 0: the most recent round trip time, the out of order bytes (Linux counts
// packets) and most of the TCP Fast Open flags. So do those the running kernel is too old to fill in.
// Test: tests/src/tcp_connection_info.c in darling
long sockopt_extra_get_tcp_connection_info(int fd, void* optval, int* optlen)
{
	const long domain = get_socket_int(fd, L_SO_DOMAIN);
	// macOS looks at the descriptor before this pointer, and at the kind of socket after it
	if (domain >= 0 && optlen == NULL)
		return -EFAULT;
	long r = check_tcp_socket(fd, domain);
	if (r < 0)
		return r;

	struct l_tcp_info in;
	memset(&in, 0, sizeof(in));
	unsigned int len = sizeof(in);
	r = l_getsockopt(fd, L_IPPROTO_TCP, L_TCP_INFO, &in, &len);
	if (r < 0)
		return errno_linux_to_bsd(r);
	int unsent = 0;
	const int listening = in.state < sizeof(tcp_states) && tcp_states[in.state] == 1;
	if (!listening && LINUX_SYSCALL(__NR_ioctl, fd, L_TIOCOUTQ, &unsent) < 0)
		unsent = 0;

	struct tcp_connection_info out;
	memset(&out, 0, sizeof(out));
	out.tcpi_state = in.state < sizeof(tcp_states) ? tcp_states[in.state] : 0;
	out.tcpi_snd_wscale = in.wscales & 0xf;
	out.tcpi_rcv_wscale = in.wscales >> 4;
	// The same bits in both systems
	out.tcpi_options = in.options & (TCPCI_OPT_TIMESTAMPS | TCPCI_OPT_SACK | TCPCI_OPT_WSCALE | TCPCI_OPT_ECN);
	if (in.ca_state == L_TCP_CA_RECOVERY || in.ca_state == L_TCP_CA_LOSS)
		out.tcpi_flags |= TCPCI_FLAG_LOSSRECOVERY;
	if (in.reord_seen)
		out.tcpi_flags |= TCPCI_FLAG_REORDERING_DETECTED;
	out.tcpi_rto = in.rto / 1000; // microseconds to milliseconds
	out.tcpi_maxseg = in.snd_mss;
	out.tcpi_snd_ssthresh = in.snd_ssthresh >= L_TCP_INFINITE_SSTHRESH ? BSD_TCP_MAX_SSTHRESH :
		segments_to_bytes(in.snd_ssthresh, in.snd_mss);
	out.tcpi_snd_cwnd = segments_to_bytes(in.snd_cwnd, in.snd_mss);
	out.tcpi_snd_wnd = in.snd_wnd;
	out.tcpi_snd_sbbytes = (uint32_t)unsent;
	out.tcpi_rcv_wnd = in.rcv_wnd;
	out.tcpi_srtt = in.rtt / 1000;
	out.tcpi_rttvar = in.rttvar / 1000;
	out.tcpi_tfo_syn_data_acked = (in.options & L_TCPI_OPT_SYN_DATA) != 0;
	out.tcpi_txpackets = in.data_segs_out;
	out.tcpi_txbytes = in.bytes_sent;
	out.tcpi_txretransmitbytes = in.bytes_retrans;
	out.tcpi_txretransmitpackets = in.total_retrans;
	out.tcpi_rxpackets = in.data_segs_in;
	out.tcpi_rxbytes = in.bytes_received;

	if (optval == NULL)
	{
		*optlen = 0;
		return 0;
	}
	// A shorter buffer gets the leading bytes.
	if (*optlen < 0 || *optlen > (int)sizeof(out))
		*optlen = sizeof(out);
	memcpy(optval, &out, *optlen);
	return 0;
}

static unsigned char anyif_flags[EXTRA_FDS / 8], recvif_flags[EXTRA_FDS / 8], recvdst_flags[EXTRA_FDS / 8],
	pktinfo_user[EXTRA_FDS / 8], v6only_hidden[EXTRA_FDS / 8];

#define BIT(a, fd) ((fd) >= 0 && (fd) < EXTRA_FDS && (((a)[(fd) / 8] & (1 << ((fd) % 8))) != 0))

static void setbit_(unsigned char* a, int fd, int on)
{
	if (fd < 0 || fd >= EXTRA_FDS)
		return;
	if (on) a[fd / 8] |= (unsigned char)(1 << (fd % 8));
	else a[fd / 8] &= (unsigned char)~(1 << (fd % 8));
}

void sockopt_extra_note_pktinfo(int fd, int on) { setbit_(pktinfo_user, fd, on); }
int sockopt_extra_recvif(int fd) { return BIT(recvif_flags, fd); }
int sockopt_extra_recvdst(int fd) { return BIT(recvdst_flags, fd); }
int sockopt_extra_pktinfo_user(int fd) { return BIT(pktinfo_user, fd); }
void sockopt_extra_note_v6only(int fd) { setbit_(v6only_hidden, fd, 1); }
int sockopt_extra_v6only_hidden(int fd) { return BIT(v6only_hidden, fd); }

long sockopt_extra_set_flag(int fd, int level, int optname, const void* optval, int optlen)
{
	int domain = l_domain(fd);
	if (domain < 0)
		return -ENOTSOCK;
	if (optval == NULL || optlen < (int)sizeof(int))
		return -EINVAL;
	int on = *(const int*)optval != 0;
	if (level == 0 && (optname == BSD_IP_RECVIF || optname == BSD_IP_RECVDSTADDR_OPT))
	{
		if (domain != L_AF_INET && domain != L_AF_INET6)
			return -EINVAL;
		// Linux's IP_PKTINFO carries both the interface index and the destination address. Keep it enabled
		// while any of the three options is on.
		int other = optname == BSD_IP_RECVIF ? BIT(recvdst_flags, fd) : BIT(recvif_flags, fd);
		int v = on || other || BIT(pktinfo_user, fd);
		long r = l_setsockopt(fd, 0, L_IP_PKTINFO, &v, sizeof(v));
		if (r < 0)
			return errno_linux_to_bsd(r);
		setbit_(optname == BSD_IP_RECVIF ? recvif_flags : recvdst_flags, fd, on);
		return 0;
	}
	setbit_(anyif_flags, fd, on);
	return 0;
}

long sockopt_extra_get_flag(int fd, int level, int optname, void* optval, int* optlen)
{
	if (l_domain(fd) < 0)
		return -ENOTSOCK;
	int v;
	if (level == 0 && optname == BSD_IP_RECVIF)
		v = sockopt_extra_recvif(fd);
	else if (level == 0 && optname == BSD_IP_RECVDSTADDR_OPT)
		v = sockopt_extra_recvdst(fd);
	else
		v = BIT(anyif_flags, fd);
	return tc_option_value(v, optval, optlen);
}

void sockopt_extra_closed(int fd)
{
	setbit_(anyif_flags, fd, 0);
	setbit_(recvif_flags, fd, 0);
	setbit_(recvdst_flags, fd, 0);
	setbit_(pktinfo_user, fd, 0);
	setbit_(v6only_hidden, fd, 0);
	if (fd >= 0 && fd < EXTRA_FDS)
	{
		tc_class[fd] = 0;
		tc_recv[fd / 8] &= (unsigned char)~(1 << (fd % 8));
		tc_svc_set[fd / 8] &= (unsigned char)~(1 << (fd % 8));
	}
}
