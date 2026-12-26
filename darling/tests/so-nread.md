# SO_NREAD and SO_NWRITE

`so-nread.c` reads the two socket options with `getsockopt(SOL_SOCKET, ...)`. Build it with the guest toolchain
for x86_64 and i386 and run both under Darling; it prints `PASS`, or names each failed check and exits 1.

It checks that on a TCP connection over loopback `SO_NREAD` is 0 before anything is sent, then the number of bytes
written and not yet read, and that `SO_NWRITE` is 0 while nothing is waiting to be sent; that on a UDP socket
`SO_NREAD` is the size of the first datagram waiting, not of all of them; and that `/dev/null` fails with
`ENOTSOCK`. On macOS 26.7.3 (x86_64) the test passes.

Before the change both options failed with `EINVAL`. The Network framework asks for `SO_NREAD` whenever a socket
becomes readable, and logged one error per read.
