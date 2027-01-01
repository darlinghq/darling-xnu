# getifaddrs with IPv6 addresses

`getifaddrs-ipv6.c` checks the interface list that libc builds from the NET_RT_IFLIST sysctl. Build it with the
guest toolchain for x86_64 and i386 and run both under Darling; it prints `PASS` with the number of interfaces and
IPv6 addresses, or names each failed check and exits 1. It prints no addresses.

It checks that each interface has exactly one AF_LINK entry, with its index, before its addresses; that 127.0.0.1
and ::1 are on the loopback interface, ::1 with a /128 netmask; that every IPv6 entry has a 28-byte address and an
AF_INET6 netmask of the same length; and that a link-local address carries its interface in `sin6_scope_id` and not
inside the address bytes, while other addresses have no scope. On macOS 26.7.3 (x86_64) the test passes.

Before the change Darling listed no IPv6 addresses and gave an interface with several IPv4 addresses one link entry
per address.
