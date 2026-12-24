// getifaddrs(3) lists each interface once (its AF_LINK entry, before its addresses), with its IPv4 and IPv6
// addresses. IPv6 entries carry a full-length netmask, and a link-local address gives its interface in sin6_scope_id
// rather than inside the address. See getifaddrs-ipv6.md. Prints no addresses.
#include <errno.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <net/if_dl.h>
#include <netinet/in.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>

static int failures;

static void check(int condition, const char* what, const char* name)
{
	if (!condition) {
		printf("FAIL: %s (%s)\n", what, name);
		failures++;
	}
}

static int prefix_length(const struct sockaddr_in6* mask)
{
	int length = 0;
	for (int i = 0; i < 16; i++) {
		for (int bit = 7; bit >= 0; bit--) {
			if (!(mask->sin6_addr.s6_addr[i] & (1 << bit)))
				return length;
			length++;
		}
	}
	return length;
}

int main(void)
{
	struct ifaddrs* list;
	if (getifaddrs(&list) != 0) {
		printf("FAIL: getifaddrs (errno %d)\n", errno);
		return 1;
	}

	char links[64][IFNAMSIZ];
	int link_count = 0, loopback_v4 = 0, loopback_v6 = 0, ipv6 = 0;
	for (struct ifaddrs* entry = list; entry; entry = entry->ifa_next) {
		if (!entry->ifa_addr)
			continue;
		int seen = 0;
		for (int i = 0; i < link_count; i++)
			seen |= strcmp(links[i], entry->ifa_name) == 0;

		switch (entry->ifa_addr->sa_family) {
		case AF_LINK: {
			check(!seen, "one link entry per interface", entry->ifa_name);
			const struct sockaddr_dl* link = (const void*)entry->ifa_addr;
			check(link->sdl_index == if_nametoindex(entry->ifa_name), "link entry: interface index", entry->ifa_name);
			if (!seen && link_count < 64)
				strlcpy(links[link_count++], entry->ifa_name, IFNAMSIZ);
			break;
		}
		case AF_INET: {
			check(seen, "IPv4 address after the link entry", entry->ifa_name);
			const struct sockaddr_in* address = (const void*)entry->ifa_addr;
			check(address->sin_len == sizeof(struct sockaddr_in), "IPv4 address: length", entry->ifa_name);
			if ((entry->ifa_flags & IFF_LOOPBACK) && address->sin_addr.s_addr == htonl(INADDR_LOOPBACK))
				loopback_v4 = 1;
			break;
		}
		case AF_INET6: {
			ipv6++;
			check(seen, "IPv6 address after the link entry", entry->ifa_name);
			const struct sockaddr_in6* address = (const void*)entry->ifa_addr;
			const struct sockaddr_in6* mask = (const void*)entry->ifa_netmask;
			check(address->sin6_len == sizeof(struct sockaddr_in6), "IPv6 address: length", entry->ifa_name);
			check(mask && mask->sin6_family == AF_INET6 && mask->sin6_len == sizeof(struct sockaddr_in6),
				"IPv6 netmask: an AF_INET6 sockaddr", entry->ifa_name);
			if (IN6_IS_ADDR_LINKLOCAL(&address->sin6_addr)) {
				check(address->sin6_addr.s6_addr[2] == 0 && address->sin6_addr.s6_addr[3] == 0,
					"link-local address: no embedded scope", entry->ifa_name);
				check(address->sin6_scope_id == if_nametoindex(entry->ifa_name), "link-local address: scope is the interface",
					entry->ifa_name);
			} else {
				check(address->sin6_scope_id == 0, "global or loopback address: no scope", entry->ifa_name);
			}
			if (IN6_IS_ADDR_LOOPBACK(&address->sin6_addr)) {
				loopback_v6 = 1;
				check(entry->ifa_flags & IFF_LOOPBACK, "::1 is on the loopback interface", entry->ifa_name);
				check(mask && prefix_length(mask) == 128, "::1 has a /128 netmask", entry->ifa_name);
			}
			break;
		}
		}
	}
	freeifaddrs(list);

	check(link_count > 0, "at least one interface", "-");
	check(loopback_v4, "127.0.0.1 on the loopback interface", "-");
	check(loopback_v6, "::1 on the loopback interface", "-");
	if (failures) {
		printf("%d failure(s)\n", failures);
		return 1;
	}
	printf("PASS (%d interfaces, %d IPv6 addresses)\n", link_count, ipv6);
	return 0;
}
