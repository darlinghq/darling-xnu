// Copyright (C) 2026 Lê Đình Quốc Hưng (@bobbyshop-vui)

#ifndef DARLING_EMULATION_COMMON_XSYM_H
#define DARLING_EMULATION_COMMON_XSYM_H

/*
 * Symbolic links on filesystems that cannot store them (FAT, exFAT), kept as
 * "XSym" files.  See xsym.c.  Every function returns a negative Linux errno
 * on failure.
 */

#define XSYM_FILE_SIZE 1067
#define XSYM_TARGET_MAX 1023

struct linux_stat;

/* Target of the XSym link at (dfd, path), not NUL-terminated, truncated to
 * bufsize; returns the full target length, or -LINUX_EINVAL when the object
 * is not an XSym link (as readlink does for a non-link). */
int xsym_read(int dfd, const char* path, char* buf, int bufsize);

/* If st (from an lstat of (dfd, path)) is an XSym link, turn it into the
 * stat of a symbolic link and return 1; otherwise leave it and return 0. */
int xsym_stat_fixup(int dfd, const char* path, struct linux_stat* st);

/* Create an XSym link at (dfd, path) pointing to target.  Returns 0, or
 * -LINUX_EOPNOTSUPP if path is not on a filesystem that uses XSym links
 * (nothing is created then), or another error such as -LINUX_EEXIST. */
int xsym_create(int dfd, const char* path, const char* target);

/* 1 if the directory open as fd is on a filesystem that uses XSym links. */
int xsym_fd_on_xsym_fs(int fd);

#endif
