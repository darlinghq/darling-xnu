#ifndef _VCHROOT_EXPAND_H
#define _VCHROOT_EXPAND_H

#define VCHROOT_FOLLOW	1
// fail with -LINUX_ELOOP on any symlink that would have to be followed (O_NOFOLLOW_ANY)
#define VCHROOT_NOFOLLOW_ANY	2
// refuse a path that leaves the starting directory: absolute, "..", or an absolute symlink (O_RESOLVE_BENEATH).
// The refusal is -LINUX_EXDEV, as from openat2(), which callers report as ENOTCAPABLE.
#define VCHROOT_RESOLVE_BENEATH	4
#define VCHROOT_STRICT	(VCHROOT_NOFOLLOW_ANY | VCHROOT_RESOLVE_BENEATH)
struct vchroot_expand_args
{
	char path[4096]; // contains evaluated path on return
	unsigned int flags;
	int dfd; // base directory when path is relative
	int start_len; // set on return: length of dfd's path at the head of path, -1 if the lookup did not stay on it
};

struct vchroot_fdpath_args
{
	int fd;
	char* path;
	unsigned int maxlen;
};

struct vchroot_unexpand_args
{
	char path[4096];
};

int vchroot_expand(struct vchroot_expand_args* args);

// After a VCHROOT_RESOLVE_BENEATH lookup: makes the path relative to dfd again, so that renaming the starting
// directory cannot redirect the caller's system call. A path that went through a mount stays absolute.
static inline void vchroot_rebase_beneath(struct vchroot_expand_args* args)
{
	if (!(args->flags & VCHROOT_RESOLVE_BENEATH) || args->start_len < 0)
		return;
	const char* rest = args->path + args->start_len;
	while (*rest == '/')
		rest++;
	if (!*rest)
		rest = ".";
	char* out = args->path;
	do
		*out++ = *rest;
	while (*rest++);
}
int vchroot_unexpand(struct vchroot_unexpand_args* args);
int vchroot_fdpath(struct vchroot_fdpath_args* args);

#endif // _VCHROOT_EXPAND_H
