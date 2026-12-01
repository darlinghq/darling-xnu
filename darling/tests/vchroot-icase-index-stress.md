# Case-insensitive lookup in a large directory under changes from another process

`vchroot-icase-index-stress.c` is a guest test of the case-insensitive lookup in `vchroot_userspace.c` for a directory
with thousands of entries (see `vchroot-icase-index.md`). One process creates, renames and unlinks entries while
another looks names up in a different case than they are stored in, with three threads meanwhile looking up unchanged and
missing names in the same directory. Whatever the lookup remembers about the directory, each lookup must agree with the
directory as it is at the time of the call, the first one after another process's change included.

Build it as a Darwin executable (x86_64 and i386) against libSystem and run it in the guest:

    clang -target x86_64-apple-macos11 -D__DARWIN_ONLY_UNIX_CONFORMANCE=1 -o vchroot-icase-index-stress darling/tests/vchroot-icase-index-stress.c
    ./vchroot-icase-index-stress

It takes about one minute. Each of 8 rounds looks up enough names for the directory to be indexed, then has the other
process create a name, rename it, and create and unlink another one, each time checking at once. Even rounds move the
directory's modification time into the past; odd rounds wait for the directory to settle by itself. A burst of 20 create
and unlink pairs follows with no time to settle.
