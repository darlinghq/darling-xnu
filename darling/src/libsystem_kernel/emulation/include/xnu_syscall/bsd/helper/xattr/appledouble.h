/*
 * Copyright (C) 2026 Lubos Dolezel
 *
 * Extended attributes that do not fit the host file system, kept in an
 * AppleDouble "._<name>" file next to the file they belong to, the way macOS
 * does for volumes without native extended attributes.
 *
 * All paths are host paths (already expanded by vchroot) given as a directory
 * descriptor and a path, like the *at() system calls take them. All results
 * are 0, a length or a negative BSD errno. APPLEDOUBLE_UNUSABLE means that the
 * file cannot have a sidecar (its name starts with "._", or the name is
 * already taken by something that is not an AppleDouble file), so the caller
 * keeps the error of the native attempt.
 */
#ifndef DARLING_EMULATION_XATTR_APPLEDOUBLE_H
#define DARLING_EMULATION_XATTR_APPLEDOUBLE_H

#define APPLEDOUBLE_UNUSABLE (-100000)
// appledouble_write_rsrc cannot write the fork where it is (no sidecar, no fork in it, or a layout with something
// after the fork): the caller writes the whole fork with appledouble_set.
#define APPLEDOUBLE_REWRITE (-100001)

#define APPLEDOUBLE_FINDERINFO_NAME "com.apple.FinderInfo"
#define APPLEDOUBLE_RESOURCEFORK_NAME "com.apple.ResourceFork"

// A named attribute, including the Finder Info and the resource fork, as getxattr(2) reads it. `pos` is only
// valid for the resource fork. A NULL `value` asks for the size. -ENOATTR if there is no sidecar or no such attribute.
// The resource fork is read where it is in the file (only the part asked for); the others from the whole file.
long appledouble_get(int dfd, const char* path, const char* name, void* value, unsigned long size, unsigned long pos);

// Replaces an attribute. `options` are the DARWIN_XATTR_CREATE / DARWIN_XATTR_REPLACE flags, judged against the
// sidecar only. The sidecar is written to a new file that replaces the old one, so readers never see a half-written file.
long appledouble_set(int dfd, const char* path, const char* name, const void* value, unsigned long size, int options);

// Writes `size` bytes of a resource fork that the sidecar already has at `pos` of the fork, where the fork is in the
// file, the way xnu writes it: the fork grows at the end of the file (zeroes between its old end and `pos`) and
// never shrinks, and only the length in the header changes. A reader sees the old length or the new one. 0, a
// negative BSD errno or APPLEDOUBLE_REWRITE.
long appledouble_write_rsrc(int dfd, const char* path, const void* value, unsigned long size, unsigned long pos);

// -ENOATTR if there is no such attribute. Removing the last attribute removes the sidecar.
long appledouble_remove(int dfd, const char* path, const char* name);

// Writes the NUL-separated names into `buf` (as far as it goes) and returns their total length, 0 without a sidecar.
long appledouble_list(int dfd, const char* path, char* buf, unsigned long bufsize);

// The sidecar of a file that is being unlinked or renamed. On a volume without native extended attributes the
// VFS of macOS removes the "._" file together with its file and renames it together with it.
// appledouble_unlink_begin is called before the file is unlinked and tells whether the sidecar goes with it (a file
// that keeps another hard link keeps its sidecar); appledouble_unlink_end is called after the unlink succeeded.
int appledouble_unlink_begin(int dfd, const char* path);
void appledouble_unlink_end(int dfd, const char* path);
// Called after a successful rename.
void appledouble_rename(int olddfd, const char* oldpath, int newdfd, const char* newpath);

#endif
