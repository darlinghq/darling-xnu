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
int vchroot_unexpand(struct vchroot_unexpand_args* args);
int vchroot_fdpath(struct vchroot_fdpath_args* args);

#endif // _VCHROOT_EXPAND_H
