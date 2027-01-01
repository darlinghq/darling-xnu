# com.apple.netsrc

`netsrc-control.c` finds the `com.apple.netsrc` kernel control with `CTLIOCGINFO`, connects to it and sends
requests in the layout of `bsd/net/netsrc.h`:

- version 2 for `127.0.0.1`: a version 2 reply with the source `127.0.0.1`, `NETSRC_FLAG_ROUTEABLE` and
  `NETSRC_FLAG_DIRECT`, an interface index, and label 4 and precedence 35 for source and destination (the
  IPv4 entry of the RFC 6724 default policy table);
- version 1: the shorter version 1 reply;
- `::1`: source `::1`, destination label 0 and precedence 50 (RFC 6724);
- an unknown version and a destination without a family get no reply. macOS also fails the send with
  `EINVAL`; Darling answers asynchronously and the send succeeds, so the test accepts both.

It prints no addresses. All checks pass on macOS 26.7.3 (x86_64) and in Darling (x86_64 and i386). Before the
change `CTLIOCGINFO` did not know the control.
