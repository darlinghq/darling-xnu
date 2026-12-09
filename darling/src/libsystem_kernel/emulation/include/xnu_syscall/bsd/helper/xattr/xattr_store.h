/*
 * Copyright (C) 2026 Lubos Dolezel
 *
 * The extended attributes of a file as the guest sees them: the Linux "user." attributes of the host file, and
 * where those cannot hold an attribute (a value above the host limit, or no user attributes on the file
 * system), the AppleDouble sidecar of the file (see appledouble.h). The extended attribute system calls
 * (getxattr and the others) and getattrlist are built on this.
 */
#ifndef DARLING_EMULATION_XATTR_STORE_H
#define DARLING_EMULATION_XATTR_STORE_H

// A file, either by descriptor (fd >= 0) or by host path (the result of vchroot_expand, with the directory
// descriptor it is relative to). `nofollow` says that the path is a symbolic link itself, not what it points to.
struct xattr_target
{
	int fd;
	int dfd;
	const char* path;
	int nofollow;
};

// Like the system calls, with the DARWIN_XATTR_* options. They return the BSD result: a length (getxattr,
// listxattr), 0, or a negative errno.
long xattr_store_get(const struct xattr_target* t, const char* name, void* value, unsigned long size,
		unsigned int pos, int options);
long xattr_store_set(const struct xattr_target* t, const char* name, const void* value, unsigned long size,
		unsigned int pos, int options);
long xattr_store_remove(const struct xattr_target* t, const char* name, int options);
long xattr_store_list(const struct xattr_target* t, char* namebuf, unsigned long size, int options);

// The length of the resource fork, 0 if there is none.
unsigned long long xattr_store_rsrc_length(const struct xattr_target* t);

#endif
