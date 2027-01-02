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

/*
 * On a file system with user attributes the sidecar is Darling's own storage, not a file of the guest. It is named
 * ".~da.<name>" (".~dn.<name>" while it is being replaced), so that the guest can have a "._<name>" of its own, and
 * it is Darling's only if the file it belongs to has the host attribute APPLEDOUBLE_MARK and it has Darling's filler.
 * Such a file does not exist for the guest: it is not found by any name and not listed. Any other file with such a
 * name is an ordinary file.
 */
#define APPLEDOUBLE_MARK "user.darling.overflow"
// the Darwin name of that attribute, which the guest can neither read, set nor remove
#define APPLEDOUBLE_MARK_DARWIN_NAME "darling.overflow"

static inline int appledouble_store_name(const char* name)
{
	return name[0] == '.' && name[1] == '~' && name[2] == 'd' && (name[3] == 'a' || name[3] == 'n') && name[4] == '.';
}

// Whether the host path (relative to `dfd` if not absolute) names such a file
int appledouble_hidden(int dfd, const char* path);
// The same for the entry `name` of the open directory `dirfd`
int appledouble_entry_hidden(int dirfd, const char* name);
// Removes the sidecars of files that are gone, if the directory has nothing else. Whether it removed anything.
int appledouble_remove_orphans(int dfd, const char* path);

// The sidecar of a file that is being unlinked or renamed. On a volume without native extended attributes the
// VFS of macOS removes the "._" file together with its file and renames it together with it.
// The locks of the directories of files whose sidecar a call moves or removes, which the writers of sidecars take.
// Released at the end of the scope.
struct appledouble_locks
{
	long fd[2];
};
void appledouble_unlock(struct appledouble_locks* locks);
#define APPLEDOUBLE_LOCKS(var) \
	__attribute__((cleanup(appledouble_unlock))) struct appledouble_locks var = { { -1, -1 } }

// The _begin functions are called before the system call, and what they return is given to the _end function after it
// succeeded. A "._" file of a file that keeps another hard link stays; every link has its own name of Darling's sidecar.
int appledouble_unlink_begin(int dfd, const char* path, struct appledouble_locks* locks);
void appledouble_unlink_end(int dfd, const char* path, int sidecars);
int appledouble_rename_begin(int olddfd, const char* oldpath, int newdfd, const char* newpath,
		struct appledouble_locks* locks);
void appledouble_rename_end(int olddfd, const char* oldpath, int newdfd, const char* newpath, int sidecars,
		int exchange, const struct appledouble_locks* locks);
// Called after a successful link.
void appledouble_linked(int olddfd, const char* oldpath, int newdfd, const char* newpath);

#endif
