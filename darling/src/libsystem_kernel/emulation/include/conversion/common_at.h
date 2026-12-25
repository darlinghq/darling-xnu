#ifndef _COMMON_AT_H
#define _COMMON_AT_H

// Common declarations for the *at family of system calls

#include <sys/errno.h>

#include <darling/emulation/conversion/duct_errno.h>
#include <darling/emulation/conversion/errno.h>
#include <darling/emulation/linux_premigration/vchroot_expand.h>

#define LINUX_AT_INVALID 		0x1
#define LINUX_AT_FDCWD	-100
#define LINUX_AT_SYMLINK_NOFOLLOW	0x100
#define LINUX_AT_EACCESS			0x200
#define LINUX_AT_REMOVEDIR			0x200
#define LINUX_AT_SYMLINK_FOLLOW		0x400
#define LINUX_AT_EMPTY_PATH		0x1000

#define BSD_AT_FDCWD	-2
#define BSD_AT_SYMLINK_NOFOLLOW		0x20
#define BSD_AT_REMOVEDIR			0x80
#define BSD_AT_SYMLINK_FOLLOW		0x40
#define BSD_AT_EACCESS			0x10
#define BSD_AT_REMOVEDIR_DATALESS		0x100
#define BSD_AT_REALDEV 			0x200
#define BSD_AT_FDONLY			0x400
// newer XNU flags (sys/fcntl.h of current SDKs)
#define BSD_AT_SYMLINK_NOFOLLOW_ANY	0x800
#define BSD_AT_RESOLVE_BENEATH		0x2000
#define BSD_AT_NODELETEBUSY		0x4000
#define BSD_AT_UNIQUE			0x8000

int atflags_bsd_to_linux(int flags);

int atfd(int fd);

// vchroot_expand() flags for AT_SYMLINK_NOFOLLOW_ANY and AT_RESOLVE_BENEATH
static inline int atflags_bsd_to_vchroot(int flags)
{
	return ((flags & BSD_AT_SYMLINK_NOFOLLOW_ANY) ? VCHROOT_NOFOLLOW_ANY : 0) |
		((flags & BSD_AT_RESOLVE_BENEATH) ? VCHROOT_RESOLVE_BENEATH : 0);
}

// an error of vchroot_expand(), which may be a RESOLVE_BENEATH refusal
static inline int errno_vchroot_to_bsd(int err)
{
	return err == -LINUX_EXDEV ? -ENOTCAPABLE : errno_linux_to_bsd(err);
}

#endif // _COMMON_AT_H
