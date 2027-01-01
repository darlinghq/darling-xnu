#ifndef LINUX_GETUID_H
#define LINUX_GETUID_H

#include <stdint.h>

long sys_getuid(void);

void __getuidgid(int32_t* uid, int32_t* gid);
long __setuidgid(int32_t uid, int32_t gid);

void __apply_guest_uid(int32_t uid);
void __apply_inherited_guest_uid(void);
void __uidgid_postfork_child(void);
long __access_as_guest(int dfd, const char* path, int mode);
long __open_for_emulation(int dfd, const char* path, int linux_flags);

#endif // LINUX_GETUID_H
