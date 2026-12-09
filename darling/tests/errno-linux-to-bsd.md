# Linux-to-BSD errno translation

Compile `errno-linux-to-bsd.c` on the Linux host against the emulation headers
and Darwin `bsd/sys/errno.h` cleanly isolated from host `<sys/errno.h>`.

Verify `errno_linux_to_bsd()`:
- Maps `LINUX_ENOKEY` (126), `LINUX_EKEYEXPIRED`, `LINUX_EKEYREVOKED`,
  `LINUX_EKEYREJECTED`, `LINUX_EOWNERDEAD` (130), `LINUX_ENOTRECOVERABLE` (131),
  `LINUX_ERFKILL`, `LINUX_EHWPOISON`, `LINUX_E2BIG`, `LINUX_EBADFD`, `LINUX_ENONET`,
  `LINUX_EREMOTEIO`, `LINUX_ENOMEDIUM`, `LINUX_EMEDIUMTYPE`, and `LINUX_EUCLEAN`.
- Fixes `LINUX_ENOTSUP` macro expansion (`EOPNOTSUPP` = 102) overwriting
  `linux_to_darwin[LINUX_ENETRESET]`.
- Falls back to `EIO` (with sign preservation and `INT_MIN` safety) when an
  errno is unmapped or exceeds Darwin `ELAST` (`106`), preventing
  `strerror_r()` from failing with `EINVAL`.
