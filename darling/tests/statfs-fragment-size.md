# statfs block size

`statfs-fragment-size.c` tests `statfs_linux_to_bsd64()`. Linux counts the blocks of a filesystem in units of
`f_frsize`; its `f_bsize` is the preferred transfer size. macOS counts them in `f_bsize` and reports the transfer size
as `f_iosize`. The two Linux fields are equal on most local filesystems (and on every filesystem of the usual test
hosts), so the test includes `common.c` directly and runs on the host with filesystems where they differ. Build it with
the SDK-less include shim:

    T=$(mktemp -d) && mkdir -p $T/inc/darling && ln -s $PWD/darling/src/libsystem_kernel/emulation/include $T/inc/darling/emulation
    cc -Wall -Wextra -I$T/inc darling/tests/statfs-fragment-size.c -o $T/statfs-fragment-size && $T/statfs-fragment-size

Expected output ends with `PASS: statfs_fragment_size`.
