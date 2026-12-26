# vchroot: F_GETPATH on an unlinked file

`vchroot-fdpath-unlinked.c` is a host test of `vchroot_fdpath()` in `vchroot_userspace.c`, which answers
`fcntl(fd, F_GETPATH)`. It reads `/proc/self/fd/N`, and Linux appends " (deleted)" to that link once the file is
unlinked. macOS does not (black-box probe on macOS 26.1): `F_GETPATH` on an open file returns its path; after `unlink()`
it still succeeds and returns the original path, with no suffix; after `rename()` it returns the new path. SQLite under
Apple's Notes took `NoteStore.sqlite.lock (deleted)` for the name of a lock directory.

The suffix is dropped unless the link text, taken as it is with the suffix, names the very file the descriptor is open on
(`lstat()` succeeds and its `st_dev`/`st_ino` equal those of `fstat(fd)`). A link count does not tell: a file with a
hard link left, or a lower-layer file of an overlay prefix, unlinked under one name has `st_nlink` 1 and still reads
" (deleted)". A file whose real name ends in " (deleted)" is found by that name, so it keeps it. If `fstat()` fails the
link is left as it is. Known wrong either way: descriptors with no path (`memfd_create()`, `O_TMPFILE`) read
`/memfd:name (deleted)` or `/#inode (deleted)`, and macOS has nothing to compare with.

The test makes a prefix in a scratch directory and checks that `vchroot_fdpath()` gives:

1. the guest path of an open file;
2. the same guest path after the file is unlinked, without " (deleted)";
3. the full name of a linked file called `x (deleted)`;
4. the old guest path of a file unlinked under one name that still has another hard link;
5. the new guest path after `rename()`.

    T=$(mktemp -d) && mkdir -p $T/inc/darling && ln -s $PWD/darling/src/libsystem_kernel/emulation/include $T/inc/darling/emulation
    cc -g -O1 -Wall -I$T/inc -o $T/fdpath-unlinked darling/tests/vchroot-fdpath-unlinked.c && $T/fdpath-unlinked

Expected output: `PASS vchroot fdpath unlinked`.
