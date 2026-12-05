# vchroot: the symbolic link limit

`vchroot-eloop.c` is a host test of `vchroot_expand()` in `vchroot_userspace.c`. macOS follows 32 symbolic links in one
path lookup (`MAXSYMLINKS`) and fails the 33rd with `ELOOP`, counted over the whole path (black-box observation on
macOS 26.7.3 and Mac OS X 10.14.4: a path through a link to `.` resolves when it goes through it 32 times from
`/private/tmp`, or 31 times from `/tmp`, which is a link itself, and gives `ELOOP` one time more). The translation used
to limit only how deeply links nest, so a path through a link that points to `.` (as `Ruby.framework/.../Headers/ruby/ruby`
does in the macOS SDK) translated however many times it went through the link, and a program that follows directory
links and stops on `ELOOP` never stopped.

The test makes a prefix in a scratch directory with a link to `.`, an absolute link inside the prefix, a link that climbs
and comes back, and a chain of 45 links. It translates paths that follow 1 to 45 links in each shape, and combinations of
the shapes, with and without following the last component. The walk alone must give `ELOOP` exactly when the path
follows more than 32 links. With the openat2() fast path allowed, the result must be the same, with one documented
difference: the kernel follows up to 40 links, so the fast path resolves a path of 33 to 40 links. A path of more than
40 links fails in the kernel and must still end in `ELOOP` from the walk. A path without a link must be answered by the
fast path.

    T=$(mktemp -d) && mkdir -p $T/inc/darling && ln -s $PWD/darling/src/libsystem_kernel/emulation/include $T/inc/darling/emulation
    cc -g -O1 -Wall -I$T/inc -o $T/eloop darling/tests/vchroot-eloop.c && $T/eloop

Expected output: `PASS vchroot symlink limit`.
