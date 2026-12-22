# Strict open: O_NOFOLLOW_ANY, O_RESOLVE_BENEATH, O_SEARCH/O_EXEC, AT_ flags

The flags follow XNU's `bsd/man/man2/open.2`, `vfs_lookup.c` and `vfs_syscalls.c`: `ELOOP` for a link anywhere in a
`NOFOLLOW_ANY` path, `ENOTCAPABLE` for a `RESOLVE_BENEATH` path that is absolute, follows an absolute link or takes
`..` at the starting directory (even if it would come back).

`open-strict-host.c` runs the production `openat`, `faccessat`, `fchmodat`, `unlinkat` and path lookup on the host
kernel, including a link swapped in between the lookup and the open:

    darling/tests/run-open-strict-host.sh

Expected output: `PASS strict open`. `open-strict.c` is the guest program for Darling and macOS (expected:
`PASS open strict`).

Only opens are protected against a concurrent change of the path (`openat2(RESOLVE_NO_SYMLINKS)`, Linux 5.6 or
later). The other calls check the path and then act on it.
