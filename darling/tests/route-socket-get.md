# Routing sockets

`route-socket-get.c` opens a `PF_ROUTE` socket and asks for routes with `RTM_GET`, as route(4) describes:

- `127.0.0.1` with `RTA_IFP`: an answer of the same sequence number and the process ID of the sender, marked
  `RTF_UP | RTF_DONE | RTF_HOST`, with the destination, the loopback interface (`IFT_LOOP`, its index in the
  header) and its address.
- `0.0.0.0`: the default route, through a gateway, with an empty netmask (skipped when the host has no default
  route).
- The answer to an `RTM_GET` can be read without waiting as soon as `write(2)` has returned, as the kernel answers
  within the write. Programs rely on that: they write the request and read the answer from a non-blocking socket.
- `RTM_GET_SILENT` (0x11, private in the SDK), which the reachability APIs use, is answered as an `RTM_GET`, also
  within the write.
- A wrong version, a message without a destination and `RTM_ADD` from an unprivileged process come back with
  `rtm_errno` set to `EPROTONOSUPPORT`, `EINVAL` and `EPERM`. macOS also fails the write with the same error;
  in Darling the write succeeds, so the test accepts both.

It prints no addresses. All checks pass on macOS 26.7.3 (x86_64) and in Darling (x86_64 and i386). Before
routing sockets were added `socket(PF_ROUTE, SOCK_RAW, 0)` failed with `EINVAL`; before the answers were given
within the write, the two checks that read without waiting failed and `RTM_GET_SILENT` came back with
`EOPNOTSUPP`.

Build it as a Darwin program against the SDK and run it in a prefix with the rebuilt libsystem_kernel and
darlingserver.
