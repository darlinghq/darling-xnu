#ifndef LINUX_THREAD_SELFCOUNTS_H
#define LINUX_THREAD_SELFCOUNTS_H

/* SYS_thread_selfcounts (186): types 1 to 3 write zeros (at most 16 bytes), other types are ENOTSUP. */
long sys_thread_selfcounts(int type, void* buf, unsigned long nbytes);

#endif /* LINUX_THREAD_SELFCOUNTS_H */
