# vchroot: the symbolic link limit

`vchroot-eloop.c` is a host test of `vchroot_expand()` in `vchroot_userspace.c`. macOS fails a path lookup with `ELOOP`
on the 32nd symbolic link it follows (`MAXSYMLINKS` is 32; a chain of 31 resolves, observed on macOS 26.7.3), counted
over the whole path. The translation used to limit only how deeply links nest, so a path through a link that points to
`.` (as `Ruby.framework/.../Headers/ruby/ruby` does in the macOS SDK) translated however many times it went through the
link, and a program that follows directory links and stops on `ELOOP` never stopped.

The test makes a prefix in a scratch directory with a link to `.`, an absolute link inside the prefix, a link that climbs
and comes back, and a chain of 40 links. It translates paths that follow 1 to 45 links in each shape, and combinations of
the shapes, with and without following the last component, and requires `ELOOP` exactly when the path follows more than
31 links. Every path is translated twice, once with the openat2() fast path allowed and once with the walk only, and both
must agree. A path without a link must still be answered by the fast path, and one with a link by the walk.

    T=$(mktemp -d) && mkdir -p $T/inc/darling && ln -s $PWD/darling/src/libsystem_kernel/emulation/include $T/inc/darling/emulation
    cc -g -O1 -Wall -I$T/inc -o $T/eloop darling/tests/vchroot-eloop.c && $T/eloop

Expected output: `PASS vchroot symlink limit`.
