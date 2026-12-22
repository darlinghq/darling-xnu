# Strict open: O_NOFOLLOW_ANY, O_RESOLVE_BENEATH, O_SEARCH/O_EXEC, AT_ flags

The flags follow XNU's `bsd/man/man2/open.2`, `vfs_lookup.c` and `vfs_syscalls.c`: `ELOOP` for a link anywhere in a
`NOFOLLOW_ANY` path, `ENOTCAPABLE` for a `RESOLVE_BENEATH` path that is absolute, follows an absolute link or takes
`..` at the starting directory (even if it would come back).

`open-strict-host.c` runs the production `openat`, `faccessat`, `fchmodat`, `unlinkat` and path lookup on the host
kernel, including a link swapped in between the lookup and the open:

    darling/tests/run-open-strict-host.sh

Expected output: `PASS strict open`. `open-strict.c` is the guest program for Darling and macOS (expected:
`PASS open strict`).

Darling's links that stand for host directories (`/private/tmp`, and a top-level `/NAME` leading to
`/Volumes/SystemRoot/NAME`, such as `/dev`) are mounts to a strict lookup, not symbolic links. The Termux layout's
`/private/tmp` link, which has another target, is still refused.

Guarantees against a concurrent change of the path:

- Opens use `openat2(RESOLVE_NO_SYMLINKS)`, and relative `RESOLVE_BENEATH` opens start from the caller's descriptor
  with `RESOLVE_BENEATH`, so neither a swapped-in link nor a renamed starting directory redirects them.
- Without `openat2()` (Linux before 5.6, or a seccomp filter) only a link swapped in as the last component is refused.
- A path through a mount is opened by its absolute host path.
- The other calls check the path and then act on it: a link swapped in between is followed.

`O_EXEC` and `O_SEARCH` check the type and the execute permission, then give an ordinary read-only descriptor, so
`fchmod`, `fsync`, extended attributes and locks work on it. Unlike macOS it stays readable. Only an object that cannot
be opened for reading gets an `O_PATH` descriptor, on which those calls fail with `EBADF`.
