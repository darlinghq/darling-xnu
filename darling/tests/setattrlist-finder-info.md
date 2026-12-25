# setattrlist and the Finder info

`setattrlist-finder-info.c` sets `ATTR_CMN_FNDRINFO` with `setattrlist` and `fsetattrlist` on a file and on a
directory. Build it with the guest toolchain for x86_64 and i386 and run both under Darling; it prints `PASS`, or
names each failed check and exits 1.

It checks that the 32 bytes set are what `getattrlist(ATTR_CMN_FNDRINFO)` returns and what `getxattr` returns for
`com.apple.FinderInfo`; that a buffer longer than 32 bytes is accepted and one of 16 bytes fails with `EINVAL`; that
all-zero Finder info removes the extended attribute (`getxattr` then fails with `ENOATTR`, `getattrlist` returns
zeros) and succeeds again when there is no attribute; and that the Finder info, which comes before the access mask
in the buffer, is applied together with it. On macOS 26.7.3 (x86_64) the test passes.

Before the change Darling refused `ATTR_CMN_FNDRINFO` with `EINVAL`. The iOS Simulator's poster (wallpaper) store
sets it on each descriptor folder it saves, so no wallpaper could be saved.
