// Interface properties that the networking frameworks ask for with socket ioctls: the functional type
// (SIOCGIFFUNCTIONALTYPE), the expensive, constrained and ultra-constrained flags and the delegate interface.
// Each answer is a 32-bit value in the ifreq's union. The NAT64 prefix and CLAT46 address must be missing. See ifreq-path-properties.md. Prints no names.
#include <errno.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netinet/in.h>
#include <netinet6/in6_var.h>
#include <netinet6/nd6.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <unistd.h>

// Private in the SDK (xnu bsd/sys/sockio.h).
#define SIOCGIFDELEGATE _IOWR('i', 157, struct ifreq)
#define SIOCGIFEXPENSIVE _IOWR('i', 160, struct ifreq)
#define SIOCGIFFUNCTIONALTYPE _IOWR('i', 173, struct ifreq)
#define SIOCGIFCONSTRAINED _IOWR('i', 204, struct ifreq)
#define SIOCGIFULTRACONSTRAINED _IOWR('i', 218, struct ifreq)
// struct if_nat64req and struct if_clat46req (xnu bsd/net/if_private.h) start with the interface name.
#undef SIOCGIFNAT64PREFIX
#undef SIOCGIFCLAT46ADDR
#define SIOCGIFNAT64PREFIX _IOC(IOC_INOUT, 'i', 193, 96)
#define SIOCGIFCLAT46ADDR _IOC(IOC_INOUT, 'i', 201, 36)

#define FUNCTIONAL_TYPE_LOOPBACK 1
#define FUNCTIONAL_TYPE_WIRED 2
#define FUNCTIONAL_TYPE_WIFI_INFRA 3

static int failures;

static void check(int condition, const char* what)
{
	if (!condition) {
		printf("FAIL: %s\n", what);
		failures++;
	}
}

static int query(int fd, unsigned long request, const char* name, uint32_t* value)
{
	union {
		struct ifreq ifr;
		char largest[96];
	} buffer;
	memset(&buffer, 0xa5, sizeof buffer);
	memset(buffer.ifr.ifr_name, 0, sizeof buffer.ifr.ifr_name);
	strlcpy(buffer.ifr.ifr_name, name, sizeof buffer.ifr.ifr_name);
	int status = ioctl(fd, request, &buffer);
	memcpy(value, &buffer.ifr.ifr_ifru, sizeof *value);
	return status;
}

// IPv6 neighbour discovery on an interface: plausible values, or EINVAL without IPv6, which the loopback interface has.
static void check_neighbour_discovery(int fd, const char* name, int needs_ipv6, const char* what)
{
	struct in6_ondireq request;
	memset(&request, 0xa5, sizeof request);
	memset(request.ifname, 0, sizeof request.ifname);
	strlcpy(request.ifname, name, sizeof request.ifname);
	if (ioctl(fd, SIOCGIFINFO_IN6, &request) != 0) {
		int error = errno;
		check(error == EINVAL && !needs_ipv6, what);
		printf("note: %s: errno %d\n", what, error);
		return;
	}
	check((request.ndi.flags & ND6_IFF_PERFORMNUD) && request.ndi.flags < 0x10000, what);
	check(request.ndi.linkmtu >= 1280 && request.ndi.linkmtu <= request.ndi.maxmtu, what);
	check(request.ndi.chlim > 0 && request.ndi.basereachable > 0 && request.ndi.basereachable < 0x7fffffff, what);
	// The first is in seconds and at most 1.5 times the second, which is in milliseconds.
	check(request.ndi.reachable > 0 && request.ndi.reachable <= request.ndi.basereachable / 500, what);
}

int main(void)
{
	int fd = socket(AF_INET, SOCK_DGRAM, 0);
	if (fd < 0) {
		printf("FAIL: socket (errno %d)\n", errno);
		return 1;
	}

	// The loopback interface and one other interface that is up, from getifaddrs.
	char loopback[IFNAMSIZ] = "", other[IFNAMSIZ] = "";
	struct ifaddrs* list;
	if (getifaddrs(&list) == 0) {
		for (struct ifaddrs* entry = list; entry; entry = entry->ifa_next) {
			if ((entry->ifa_flags & IFF_LOOPBACK) && !loopback[0])
				strlcpy(loopback, entry->ifa_name, sizeof loopback);
			else if (!(entry->ifa_flags & IFF_LOOPBACK) && (entry->ifa_flags & IFF_UP) && entry->ifa_addr &&
				entry->ifa_addr->sa_family == AF_INET && !other[0])
				strlcpy(other, entry->ifa_name, sizeof other);
		}
		freeifaddrs(list);
	}
	check(loopback[0] != 0, "a loopback interface");

	uint32_t value;
	check(query(fd, SIOCGIFFUNCTIONALTYPE, loopback, &value) == 0 && value == FUNCTIONAL_TYPE_LOOPBACK,
		"loopback: functional type loopback");
	check(query(fd, SIOCGIFEXPENSIVE, loopback, &value) == 0 && value == 0, "loopback: not expensive");
	check(query(fd, SIOCGIFCONSTRAINED, loopback, &value) == 0 && value == 0, "loopback: not constrained");
	check(query(fd, SIOCGIFULTRACONSTRAINED, loopback, &value) == 0 && value == 0, "loopback: not ultra-constrained");
	check(query(fd, SIOCGIFDELEGATE, loopback, &value) == 0 && value == 0, "loopback: no delegate");
	check(query(fd, SIOCGIFNAT64PREFIX, loopback, &value) == -1 && errno == ENOENT, "loopback: no NAT64 prefix");
	check(query(fd, SIOCGIFCLAT46ADDR, loopback, &value) == -1 && errno == ENOENT, "loopback: no CLAT46 address");

	if (other[0]) {
		check(query(fd, SIOCGIFFUNCTIONALTYPE, other, &value) == 0 &&
			(value == FUNCTIONAL_TYPE_WIRED || value == FUNCTIONAL_TYPE_WIFI_INFRA),
			"other interface: functional type wired or Wi-Fi");
		check(query(fd, SIOCGIFEXPENSIVE, other, &value) == 0 && value == 0, "other interface: not expensive");
		check(query(fd, SIOCGIFCONSTRAINED, other, &value) == 0 && value == 0, "other interface: not constrained");
		check(query(fd, SIOCGIFULTRACONSTRAINED, other, &value) == 0 && value == 0,
			"other interface: not ultra-constrained");
		check(query(fd, SIOCGIFDELEGATE, other, &value) == 0 && value == 0, "other interface: no delegate");
	} else {
		printf("SKIP: no interface other than loopback is up\n");
	}

	int fd6 = socket(AF_INET6, SOCK_DGRAM, 0);
	if (fd6 >= 0) {
		check_neighbour_discovery(fd6, loopback, 1, "loopback: neighbour discovery");
		if (other[0])
			check_neighbour_discovery(fd6, other, 0, "other interface: neighbour discovery");
		struct in6_ondireq request;
		memset(&request, 0, sizeof request);
		strlcpy(request.ifname, "zz9", sizeof request.ifname);
		check(ioctl(fd6, SIOCGIFINFO_IN6, &request) == -1 && errno == ENXIO, "missing interface: neighbour discovery");
		close(fd6);
	} else {
		printf("SKIP: no IPv6 socket (errno %d)\n", errno);
	}

	const char* missing = "zz9";
	unsigned long requests[] = { SIOCGIFFUNCTIONALTYPE, SIOCGIFEXPENSIVE, SIOCGIFCONSTRAINED, SIOCGIFULTRACONSTRAINED,
		SIOCGIFDELEGATE, SIOCGIFNAT64PREFIX, SIOCGIFCLAT46ADDR };
	for (size_t i = 0; i < sizeof requests / sizeof requests[0]; i++) {
		errno = 0;
		int status = query(fd, requests[i], missing, &value);
		if (!(status == -1 && errno == ENXIO)) {
			printf("FAIL: request %zu on a missing interface: %d errno %d (want ENXIO)\n", i, status, errno);
			failures++;
		}
	}
	close(fd);

	if (failures) {
		printf("%d failure(s)\n", failures);
		return 1;
	}
	printf("PASS\n");
	return 0;
}
