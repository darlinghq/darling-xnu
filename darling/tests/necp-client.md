# NECP client descriptors

`necp-client.c` covers `necp_open` and `necp_client_action` (syscalls 501 and 502). Build it with the guest
toolchain for x86_64 and i386 and run both under Darling. It prints `PASS` and exits 0, or names each failed
check and exits 1. It prints no addresses.

What it checks:

- A client with no conditions gets a satisfied path on the host's routed interface: the result carries the flags,
  the client ID, policy result 0, the interface index, its MTU and an INTERFACE entry, and a gateway when the
  route has one. A second COPY_UPDATED_RESULT returns 0, and a buffer too small for the result fails with EINVAL.
- COPY_PARAMETERS returns the parameters as added; COPY_ROUTE_STATISTICS returns 72 bytes; REMOVE works once and
  then fails with ENOENT.
- COPY_INTERFACE writes the 116-byte interface details (name, index, MTU, loopback functional type) and no more;
  index 0 fails with ENOENT, an unknown index succeeds with zeros, a buffer under 48 bytes or a 16-byte ID fails
  with EINVAL.
- A client bound to the loopback interface is satisfied, local and direct, with policy SOCKET_SCOPED and the
  interface index as its parameter; a bound name that does not exist is ignored; a remote address of 127.0.0.1
  gives POLICY_PASS on loopback; requiring the cellular type gives an unsatisfied path with only the flags, the ID
  and the policy; a listener is satisfied.
- The descriptor is readable (poll and kqueue EVFILT_READ) while a result is unread, and a null client ID copies
  the next unread result.
- Errors: ADD with no parameters or more than 2048 bytes is EINVAL, COPY_LIST without the observer flag is EACCES,
  an empty UPDATE_CACHE and unknown actions are EINVAL, COPY_CLIENT_UPDATE on a descriptor opened without the
  push flag is EINVAL, agent calls for an unknown client are ENOENT, a non-NECP descriptor is ENODEV and a closed
  one EBADF. The descriptor is close-on-exec.

All of these were observed on macOS 26.7.3 (x86_64), where the test passes too. The loopback interface's name is
taken from getifaddrs, since Darling reports the host's name for it.

The evaluator in darlingserver has its own host unit test (`dserver_necp_evaluator_test`), which also covers an
interface going down and coming back.
