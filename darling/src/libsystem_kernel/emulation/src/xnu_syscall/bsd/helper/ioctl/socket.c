#include <darling/emulation/xnu_syscall/bsd/helper/ioctl/socket.h>

#include <sys/errno.h>
#include <sys/socket.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <net/if_media.h>
#include <net/if_dl.h>
#include <net/if_types.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/mman.h>
#include <darling/emulation/xnu_syscall/bsd/impl/mman/mman.h>
#include <netinet/in.h>
#include <sys/sockio.h>
#include <netinet6/in6_var.h>
#include <netinet6/nd6.h>
#include <darling/emulation/conversion/network/ifreq.h>
#include <darling/emulation/common/base.h>
#include <darling/emulation/common/simple.h>
#include <darling/emulation/conversion/fcntl/open.h>
#include <darling/emulation/linux_premigration/linux-syscalls/linux.h>

// Private in the SDK (xnu bsd/sys/sockio.h).
#ifndef SIOCGIFDELEGATE
#define SIOCGIFDELEGATE _IOWR('i', 157, struct ifreq)
#endif
#ifndef SIOCGIFEXPENSIVE
#define SIOCGIFEXPENSIVE _IOWR('i', 160, struct ifreq)
#endif
#ifndef SIOCGIFFUNCTIONALTYPE
#define SIOCGIFFUNCTIONALTYPE _IOWR('i', 173, struct ifreq)
#endif
#ifndef SIOCGIFCONSTRAINED
#define SIOCGIFCONSTRAINED _IOWR('i', 204, struct ifreq)
#endif
#ifndef SIOCGIFULTRACONSTRAINED
#define SIOCGIFULTRACONSTRAINED _IOWR('i', 218, struct ifreq)
#endif
// struct if_nat64req and struct if_clat46req (xnu bsd/net/if_private.h) start with the interface name.
#define GET_NAT64_PREFIX _IOC(IOC_INOUT, 'i', 193, 96) // SIOCGIFNAT64PREFIX
#define GET_CLAT46_ADDRESS _IOC(IOC_INOUT, 'i', 201, 36) // SIOCGIFCLAT46ADDR

#ifndef ND6_IFF_IFDISABLED
#define ND6_IFF_IFDISABLED 0x8 // xnu bsd/netinet6/nd6.h
#endif

// Functional types (IFRTYPE_FUNCTIONAL_* in xnu bsd/net/if.h).
#define FUNCTIONAL_TYPE_LOOPBACK 1
#define FUNCTIONAL_TYPE_WIRED 2
#define FUNCTIONAL_TYPE_WIFI_INFRA 3

#define LINUX_AT_FDCWD_PATH -100
#define LINUX_F_OK 0

#define LINUX_ARPHRD_ETHER 1
#define LINUX_ARPHRD_LOOPBACK 772
#define LINUX_AF_INET 2

// Upper bound on the size of the address list read from Linux.
#define IFCONF_MAX_BYTES (1024 * 1024)

extern void* memset(void* destination, int value, size_t length);
extern void* memcpy(void* destination, const void* source, size_t n);
extern size_t strnlen(const char* string, size_t max_length);

// Length of an interface name without a Linux alias label ("name:label").
static size_t ifconf_base_name_length(const char* name)
{
	size_t length = 0;
	while (length < LINUX_IFNAMSIZ - 1 && name[length] != '\0' && name[length] != ':')
		length++;
	return length;
}

// Answers SIOCGIFCONF from Linux's address list. Darwin lists, for each interface, a
// link-level record followed by one record per address; Linux lists IPv4 addresses only.
// Records have variable length (name plus sockaddr), only whole records that fit in
// ifc_len are written, and ifc_len is set to the number of bytes written. The call
// succeeds when the buffer is too short for everything.
static int ifconf_from_linux(int fd, struct ifconf* ifc)
{
	char* list = NULL;
	int list_size = 0;
	int status;
	int space;
	int written = 0;
	struct linux_ifconf lifc = { .lifc_len = 0, .lifc_buf = NULL };
	const char* previous = NULL;
	size_t previous_length = 0;

	if (ifc == NULL)
		return -EFAULT;

	space = ifc->ifc_len > 0 ? ifc->ifc_len : 0;
	if (ifc->ifc_buf == NULL)
	{
		if (space > 0)
			return -EFAULT;
		ifc->ifc_len = 0;
		return 0;
	}

	// Linux reports the size it needs when no buffer is given; retry if the list grows.
	status = __real_ioctl(fd, LINUX_SIOCGIFCONF, &lifc);
	if (status < 0)
		return status;
	list_size = lifc.lifc_len;
	for (;;)
	{
		if (list_size < 0 || list_size > IFCONF_MAX_BYTES - 2 * (int) sizeof(struct linux_ifreq))
			return -EOVERFLOW;
		list_size += 2 * sizeof(struct linux_ifreq);
		// Mapped rather than allocated: libsystem_kernel sits below malloc.
		list = sys_mmap(NULL, list_size, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE, -1, 0);
		if ((unsigned long) list > -4096ul)
			return -ENOMEM;
		lifc.lifc_buf = list;
		lifc.lifc_len = list_size;
		status = __real_ioctl(fd, LINUX_SIOCGIFCONF, &lifc);
		if (status < 0 || lifc.lifc_len <= list_size - (int) sizeof(struct linux_ifreq))
			break;
		sys_munmap(list, list_size);
		list = NULL;
		list_size *= 2;
	}
	if (status < 0)
	{
		sys_munmap(list, list_size);
		return status;
	}

	for (int i = 0; i + (int) sizeof(struct linux_ifreq) <= lifc.lifc_len; i += sizeof(struct linux_ifreq))
	{
		struct linux_ifreq* curr = &((struct linux_ifreq*) lifc.lifc_req)[i / sizeof(struct linux_ifreq)];
		size_t name_len = ifconf_base_name_length(curr->lifr_name);
		struct ifreq* ifr;

		if (curr->lifr_addr.sa_family != LINUX_AF_INET)
			continue;

		// The link-level record comes once per interface, before its first address.
		if (previous == NULL || previous_length != name_len || __builtin_memcmp(previous, curr->lifr_name, name_len) != 0)
		{
			struct linux_ifreq hw = {0};
			struct linux_ifreq index = {0};
			struct sockaddr_dl* dl;
			size_t dl_len = offsetof(struct sockaddr_dl, sdl_data) + name_len;
			size_t record;
			int ethernet;

			memcpy(hw.lifr_name, curr->lifr_name, name_len);
			ethernet = __real_ioctl(fd, LINUX_SIOCGIFHWADDR, &hw) == 0 && hw.lifr_hwaddr.sa_family == LINUX_ARPHRD_ETHER;
			if (ethernet)
				dl_len += MAC_LENGTH;
			if (dl_len < sizeof(struct sockaddr_dl))
				dl_len = sizeof(struct sockaddr_dl);

			// A record is an ifreq, or longer when its address does not fit in one.
			record = IFNAMSIZ + dl_len;
			if (record < sizeof(struct ifreq))
				record = sizeof(struct ifreq);
			if ((size_t) (space - written) < record)
				break;

			memcpy(index.lifr_name, curr->lifr_name, name_len);
			if (__real_ioctl(fd, LINUX_SIOCGIFINDEX, &index) < 0)
				index.lifr_ifindex = 0;

			ifr = (struct ifreq*) (ifc->ifc_buf + written);
			memset(ifr, 0, record);
			memcpy(ifr->ifr_name, curr->lifr_name, name_len);

			dl = (struct sockaddr_dl*) &ifr->ifr_addr;
			dl->sdl_len = dl_len;
			dl->sdl_family = AF_LINK;
			dl->sdl_index = index.lifr_ifindex;
			dl->sdl_nlen = name_len;
			memcpy(dl->sdl_data, curr->lifr_name, name_len);
			if (ethernet)
			{
				dl->sdl_type = IFT_ETHER;
				dl->sdl_alen = MAC_LENGTH;
				memcpy(LLADDR(dl), hw.lifr_hwaddr.sa_data, MAC_LENGTH);
			}
			else
			{
				dl->sdl_type = (hw.lifr_hwaddr.sa_family == LINUX_ARPHRD_LOOPBACK) ? IFT_LOOP : IFT_OTHER;
			}
			written += record;
			previous = curr->lifr_name;
			previous_length = name_len;
		}

		// QUIRK: an address record is listed only when more than its own length
		// remains in the buffer; a link-level record needs exactly its length.
		// Not documented. Evidence: black-box observation on macOS 26.7.3
		// (tier 2): with room for the link record plus exactly one ifreq, the
		// address record is left out, with one byte more it is listed. Callers
		// that grow their buffer while ifc_len is within an ifreq of it rely on this.
		// Test: tests/src/ioctl_siocgifconf.c (test_quirk_siocgifconf_address_record_needs_spare_byte)
		if ((size_t) (space - written) <= sizeof(struct ifreq))
			break;
		ifr = (struct ifreq*) (ifc->ifc_buf + written);
		memset(ifr, 0, sizeof(struct ifreq));
		memcpy(ifr->ifr_name, curr->lifr_name, name_len);
		ifr->ifr_addr.sa_len = sizeof(struct sockaddr_in);
		ifr->ifr_addr.sa_family = AF_INET;
		memcpy(ifr->ifr_addr.sa_data, curr->lifr_addr.sa_data, sizeof(curr->lifr_addr.sa_data));
		written += sizeof(struct ifreq);
	}

	sys_munmap(list, list_size);
	ifc->ifc_len = written;
	return 0;
}

// Whether the host's interface `name` is a wireless one: Linux lists it with a
// "wireless" or "phy80211" entry in /sys/class/net/<name>/ (a host path).
static int interface_is_wireless(const char* name)
{
	static const char prefix[] = "/sys/class/net/";
	static const char* const entries[] = { "/wireless", "/phy80211" };
	size_t name_length = strnlen(name, IFNAMSIZ);
	if (name_length == 0 || name_length >= IFNAMSIZ || name[0] == '.')
		return 0;
	for (size_t i = 0; i < name_length; i++) {
		if (name[i] == '/')
			return 0;
	}
	for (int i = 0; i < 2; i++) {
		char path[sizeof(prefix) + IFNAMSIZ + 16];
		size_t length = 0;
		memcpy(path, prefix, sizeof(prefix) - 1);
		length += sizeof(prefix) - 1;
		memcpy(path + length, name, name_length);
		length += name_length;
		size_t entry_length = __builtin_strlen(entries[i]);
		memcpy(path + length, entries[i], entry_length + 1);
		if (LINUX_SYSCALL(__NR_faccessat, LINUX_AT_FDCWD_PATH, path, LINUX_F_OK) == 0)
			return 1;
	}
	return 0;
}

// The interface properties the networking frameworks ask for, each a 32-bit
// value in the request's union (xnu bsd/net/if.h), except the last two. The host has no expensive,
// constrained or delegated interfaces: those answers are 0. None translates
// between IPv4 and IPv6 either, which is ENOENT. An interface that does not
// exist fails with ENXIO, as in xnu's ifioctl.
// Test: darling/tests/ifreq-path-properties.c
static int interface_property(int fd, unsigned int cmd, struct ifreq* request)
{
	struct linux_ifreq host_request = {0};
	__builtin_memcpy(host_request.lifr_name, request->ifr_name, LINUX_IFNAMSIZ);
	host_request.lifr_name[LINUX_IFNAMSIZ - 1] = '\0';
	int status = __real_ioctl(fd, LINUX_SIOCGIFFLAGS, &host_request);
	if (status < 0)
		return status == -ENODEV ? -ENXIO : status;
	if (cmd == GET_NAT64_PREFIX || cmd == GET_CLAT46_ADDRESS)
		return -ENOENT;

	uint32_t value = 0;
	if (cmd == SIOCGIFFUNCTIONALTYPE) {
		if (if_flags_linux_to_bsd(host_request.lifr_flags) & IFF_LOOPBACK)
			value = FUNCTIONAL_TYPE_LOOPBACK;
		else if (interface_is_wireless(host_request.lifr_name))
			value = FUNCTIONAL_TYPE_WIFI_INFRA;
		else
			value = FUNCTIONAL_TYPE_WIRED;
	}
	memcpy(&request->ifr_ifru, &value, sizeof(value));
	return 0;
}

// The host's IPv6 setting `key` of an interface; `table` is "conf" or "neigh". -1 when there is none.
static int ipv6_setting(const char* table, const char* name, const char* key)
{
	char path[96], text[16];
	__simple_snprintf(path, sizeof(path), "/proc/sys/net/ipv6/%s/%s/%s", table, name, key);
	int file = LINUX_SYSCALL(__NR_openat, LINUX_AT_FDCWD_PATH, path, LINUX_O_RDONLY | LINUX_O_CLOEXEC, 0);
	if (file < 0)
		return -1;
	int length = LINUX_SYSCALL(__NR_read, file, text, sizeof(text));
	LINUX_SYSCALL(__NR_close, file);
	int value = 0, i = 0;
	for (; i < length && text[i] >= '0' && text[i] <= '9'; i++)
		value = value * 10 + (text[i] - '0');
	return i > 0 ? value : -1;
}

// IPv6 neighbour discovery on an interface (xnu bsd/netinet6/nd6.c, nd6_ioctl). Without IPv6 on it that is EINVAL.
// Test: darling/tests/ifreq-path-properties.c
static int neighbour_discovery_info(int fd, struct in6_ondireq* request)
{
	struct linux_ifreq host_request = {0};
	__builtin_memcpy(host_request.lifr_name, request->ifname, LINUX_IFNAMSIZ);
	host_request.lifr_name[LINUX_IFNAMSIZ - 1] = '\0';
	int status = __real_ioctl(fd, LINUX_SIOCGIFMTU, &host_request);
	if (status < 0)
		return status == -ENODEV ? -ENXIO : status;

	const char* name = host_request.lifr_name;
	int mtu = ipv6_setting("conf", name, "mtu");
	int hop_limit = ipv6_setting("conf", name, "hop_limit");
	int disabled = ipv6_setting("conf", name, "disable_ipv6");
	int reachable = ipv6_setting("neigh", name, "base_reachable_time_ms");
	int retransmit = ipv6_setting("neigh", name, "retrans_time_ms");
	if (mtu < 0 || hop_limit < 0 || disabled < 0 || reachable < 0 || retransmit < 0)
		return -EINVAL;

	memset(&request->ndi, 0, sizeof(request->ndi));
	request->ndi.linkmtu = mtu;
	request->ndi.maxmtu = host_request.lifr_mtu;
	request->ndi.basereachable = reachable;
	request->ndi.reachable = reachable / 1000; // in seconds, unlike the others
	request->ndi.retrans = retransmit;
	// xnu sets the first two on every interface.
	request->ndi.flags = ND6_IFF_PERFORMNUD | ND6_IFF_DAD | (disabled ? ND6_IFF_IFDISABLED : 0);
	request->ndi.chlim = hop_limit;
	return 0;
}

int handle_socket(int fd, unsigned int cmd, void* arg, int* retval)
{
	switch (cmd)
	{
        case SIOCGIFFLAGS:
        case SIOCGIFMTU: {
            if (!arg) {
                *retval = -EFAULT;
                return IOCTL_HANDLED;
            }
            struct ifreq* request = arg;
            struct linux_ifreq host_request = {0};
            __builtin_memcpy(host_request.lifr_name, request->ifr_name, LINUX_IFNAMSIZ);
            *retval = __real_ioctl(fd, cmd == SIOCGIFFLAGS ? LINUX_SIOCGIFFLAGS : LINUX_SIOCGIFMTU, &host_request);
            if (*retval >= 0) {
                if (cmd == SIOCGIFFLAGS)
                    request->ifr_flags = if_flags_linux_to_bsd(host_request.lifr_flags);
                else
                    request->ifr_mtu = host_request.lifr_mtu;
            }
            return IOCTL_HANDLED;
        }
        case SIOCGIFCONF:
            *retval = ifconf_from_linux(fd, arg);
            return IOCTL_HANDLED;
        case SIOCGIFFUNCTIONALTYPE:
        case SIOCGIFEXPENSIVE:
        case SIOCGIFCONSTRAINED:
        case SIOCGIFULTRACONSTRAINED:
        case SIOCGIFDELEGATE:
        case GET_NAT64_PREFIX:
        case GET_CLAT46_ADDRESS:
            *retval = arg ? interface_property(fd, cmd, arg) : -EFAULT;
            return IOCTL_HANDLED;
        case SIOCGIFINFO_IN6:
            *retval = arg ? neighbour_discovery_info(fd, arg) : -EFAULT;
            return IOCTL_HANDLED;
        case SIOCGIFMEDIA:
        case SIOCGIFXMEDIA: {
            if (!arg) {
                *retval = -EFAULT;
                return IOCTL_HANDLED;
            }
            struct ifmediareq* request = arg;
            struct linux_ifreq host_request = {0};
            __builtin_memcpy(host_request.lifr_name, request->ifm_name, LINUX_IFNAMSIZ);
            *retval = __real_ioctl(fd, LINUX_SIOCGIFFLAGS, &host_request);
            if (*retval < 0) {
                // XNU's ifioctl returns ENXIO for an unknown interface; __real_ioctl mapped Linux ENODEV to ENODEV.
                if (*retval == -ENODEV)
                    *retval = -ENXIO;
                return IOCTL_HANDLED;
            }
            unsigned int flags = if_flags_linux_to_bsd(host_request.lifr_flags);
            // XNU's lo0 does not implement media requests.
            if (flags & IFF_LOOPBACK) {
                *retval = -EOPNOTSUPP;
                return IOCTL_HANDLED;
            }
            // Linux has no media word; report a single autoselect medium,
            // 802.11 for Linux wireless names (wl*), Ethernet otherwise.
            int wireless = request->ifm_name[0] == 'w' && request->ifm_name[1] == 'l';
            int media = (wireless ? IFM_IEEE80211 : IFM_ETHER) | IFM_AUTO;
            request->ifm_current = media;
            request->ifm_active = media;
            request->ifm_mask = 0;
            request->ifm_status = IFM_AVALID;
            if ((flags & IFF_UP) && (flags & IFF_RUNNING))
                request->ifm_status |= IFM_ACTIVE;
            // As XNU drivers do: a NULL list asks for the count; otherwise fill up to ifm_count entries.
            if (request->ifm_ulist == NULL) {
                request->ifm_count = 1;
            } else if (request->ifm_count > 0) {
                request->ifm_ulist[0] = media;
                request->ifm_count = 1;
            }
            *retval = 0;
            return IOCTL_HANDLED;
        }
        // Mutating network configuration remains unsupported.
		case SIOCSIFFLAGS:
		case SIOCAIFADDR: // set IPv4 address
		case SIOCAIFADDR_IN6: // set IPv6 address
			*retval = -ENOTSUP;
			return IOCTL_HANDLED;
	}
	return IOCTL_PASS;
}
