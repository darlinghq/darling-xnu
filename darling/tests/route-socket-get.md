# Routing sockets

`route-socket-get.c` opens a `PF_ROUTE` socket and asks for routes with `RTM_GET`, as route(4) describes:

- `127.0.0.1` with `RTA_IFP`: an answer of the same sequence number and the process ID of the sender, marked
  `RTF_UP | RTF_DONE | RTF_HOST`, with the destination, the loopback interface (`IFT_LOOP`, its index in the
  header) and its address.
- `0.0.0.0`: the default route, through a gateway, with an empty netmask (skipped when the host has no default
  route).
- A wrong version, a message without a destination and `RTM_ADD` from an unprivileged process come back with
  `rtm_errno` set to `EPROTONOSUPPORT`, `EINVAL` and `EPERM`. macOS also fails the write with the same error;
  Darling answers asynchronously and the write succeeds, so the test accepts both.

It prints no addresses. All checks pass on macOS 26.7.3 (x86_64) and in Darling (x86_64 and i386). Before the
change `socket(PF_ROUTE, SOCK_RAW, 0)` failed with `EINVAL`.

Build it as a Darwin program against the SDK and run it in a prefix with the rebuilt libsystem_kernel and
darlingserver.
