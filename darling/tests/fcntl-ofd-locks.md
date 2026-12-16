# fcntl open file description locks and timed locks

`fcntl-ofd-locks.c` checks `F_OFD_SETLK`, `F_OFD_GETLK`, `F_OFD_SETLKWTIMEOUT` and `F_SETLKWTIMEOUT`.
Before the fix the emulation answered all of them with EINVAL, so Apple's libsqlite3 (built with
`SQLITE_ENABLE_SETLK_TIMEOUT`) failed every POSIX lock with `SQLITE_IOERR_LOCK` and Core Data could not
start. Plain `F_SETLK` worked.

What it checks, against public xnu:

1. `F_OFD_SETLK` write lock on one descriptor; a second `open()` of the same file in the same process
   gets EAGAIN for the same byte, and `F_OFD_GETLK` on it reports `F_WRLCK` at the locked range. The lock
   belongs to the file description (`bsd/kern/kern_descrip.c:1270-1275`, `lf_id` is the fileglob), so it
   conflicts inside one process; a plain POSIX lock would not (`:1316-1337`). The non-waiting form returns
   EAGAIN (`bsd/kern/kern_lockf.c:554-558`). A conflicting lock that is not on a confined descriptor
   reports `l_pid = -1` (`kern_lockf.c:1114-1122`); the test does not depend on the pid.
2. After `F_UNLCK` on the first descriptor the second can take the lock, and `F_OFD_GETLK` on the
   holder reports `F_UNLCK` (`kern_lockf.c:1123-1125`).
3. `F_OFD_SETLKWTIMEOUT` with 100 ms on a byte another description holds fails with ETIMEDOUT after at
   least about 90 ms and under 2 s. `msleep()` returns EWOULDBLOCK on timeout and `lf_setlock()` turns
   it into ETIMEDOUT (`kern_lockf.c:818-821`); the timeout is copied in as `struct flocktimeout`
   (`kern_descrip.c:1232-1241`).
4. `F_SETLKWTIMEOUT` on a free byte succeeds. After closing every descriptor, `F_OFD_SETLKWTIMEOUT` with
   a zero timeout succeeds on a free byte.
5. `F_OFD_SETLK` with `F_WRLCK` on a read-only descriptor fails with EBADF (`kern_descrip.c:1283-1287`).

6. A forked child holds the OFD lock for 50 ms; the parent's `F_OFD_SETLKWTIMEOUT` with 2 s returns 0
   after at least about 40 ms (the retry loop; a single try would fail).
7. The same with a zero timeout also returns 0 after about 40 ms: msleep() sets no deadline for a zero
   timespec (`bsd/kern/kern_synch.c:362`), so the wait is unbounded as for `F_OFD_SETLKW`.
8. `F_SETLKWTIMEOUT` is process-associated (`kern_descrip.c:1316-1337`): with a `F_SETLK` lock held by
   another descriptor of the same process, it succeeds at once. An OFD lock would conflict and time out.

`F_OFD_GETLKPID` reports like `F_OFD_GETLK`: Linux cannot match the owner pid xnu filters on
(`kern_lockf.c:1160-1163`), and it is not tested.

## Build

The `F_OFD_*` constants are PRIVATE in `bsd/sys/fcntl.h`, so the test defines them itself. Build a
Darwin executable with the SDK, on the host:

    clang -target x86_64-apple-macos10.13 -isysroot $SDK -Wall -Wextra -O1 \
        -o fcntl-ofd-locks darling/tests/fcntl-ofd-locks.c

Use `-target aarch64-apple-darwin20` for an arm64 guest.

## Run

Inside a Darling shell, with the binary reachable from the prefix:

    ./fcntl-ofd-locks

It prints `PASS fcntl ofd locks` and exits 0. On failure it prints the failing line and errno to stderr
and exits 1. It uses `/private/tmp/fcntl-ofd-locks-<pid>` and removes it.
