# F_SETCONFINED and F_GETCONFINED

`fcntl-confined.c` confines a file opened with `O_CLOFORK` and checks what the two commands report. Build it with
the guest toolchain for x86_64 and i386 and run both under Darling; it prints `PASS`, or names each failed check and
exits 1.

It checks that a new descriptor is not confined; that `F_SETCONFINED` with any value other than 0 confines it, also
a second time; that 0 fails with `EPERM` before and after; that descriptors made with `dup`, `F_DUPFD` and `dup2`
report the mark too, and a separate open of the same file does not; that a descriptor number reused for another
open is not confined; and that both commands fail with `EBADF` for a descriptor that is not open. It also checks
that `F_SETFD` takes `FD_CLOFORK` and unknown bits without an error while `F_GETFD` only reports `FD_CLOEXEC`.

macOS 26.7.3 (x86_64) passes. Before the change Darling failed every confinement check with `EINVAL`
(the command was not known) and refused `F_SETFD` with any bit other than `FD_CLOEXEC`.

Differences that are not checked: macOS refuses to confine a descriptor that was not opened with `O_CLOFORK`
(`EBADF`, also after `F_SETFD` with `FD_CLOFORK`) or whose open file has a second descriptor (`EAGAIN`), and a
confined file is not inherited by `fork` and cannot be sent to another process. Darling only records the mark and
reports it: Linux has no close-on-fork flag and no reference count to check, and nothing is refused because of it.
