#ifndef LINUX_SETTID_H
#define LINUX_SETTID_H

long sys_settid(int uid, int gid);

// Whether settid has given the process an identity that gettid can report.
extern int __identity_assumed;

#endif // LINUX_SETTID_H
