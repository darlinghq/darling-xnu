# Interface properties by ioctl

`ifreq-path-properties.c` asks for the properties that the networking frameworks read for each interface:
`SIOCGIFFUNCTIONALTYPE`, `SIOCGIFEXPENSIVE`, `SIOCGIFCONSTRAINED`, `SIOCGIFULTRACONSTRAINED` and
`SIOCGIFDELEGATE`. Build it with the guest toolchain for x86_64 and i386 and run both under Darling; it prints
`PASS`, or names each failed check and exits 1. It prints no interface names.

The loopback interface has the loopback functional type, the first other interface that is up is wired or Wi-Fi,
neither is expensive, constrained or ultra-constrained or has a delegate. The loopback interface has no NAT64 prefix
(`SIOCGIFNAT64PREFIX`) and no CLAT46 address (`SIOCGIFCLAT46ADDR`), which is `ENOENT`. Every request on an interface that
does not exist fails with `ENXIO`. On macOS 26.7.3 (x86_64) the test passes; the NAT64
and CLAT46 checks came later and follow xnu's `ifioctl`.

Before the change all five requests failed with `ENOTTY`, and the Network framework reported the host's interface
as of type "other".
