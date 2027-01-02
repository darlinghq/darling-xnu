#ifndef DARLING_POSIX_SHM_OBJECT_H
#define DARLING_POSIX_SHM_OBJECT_H

#include <darling/emulation/conversion/stat/common.h>

// The host keeps a POSIX shared memory object as a regular file in /dev/shm.
// Objects that shm_open() creates for a guest carry this mode bit (the sticky
// bit, which means nothing on a file there), so that any process that holds a
// descriptor can tell them from files, also after the name is unlinked and when
// the descriptor was inherited or received in a message.
#define POSIX_SHM_OBJECT_MARK 01000

int posix_shm_is_object(const struct linux_stat* lstat);

// Reduces the host file's attributes to those that a shared memory object has.
void posix_shm_stat_fixup(struct linux_stat* lstat);

// The length that an object gets for a requested one.
long long posix_shm_round_length(long long length);

#endif // DARLING_POSIX_SHM_OBJECT_H
