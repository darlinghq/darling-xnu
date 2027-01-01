#ifndef DARLING_ATTRIBUTE_MOUNT_STATX_H
#define DARLING_ATTRIBUTE_MOUNT_STATX_H
#include <stddef.h>
#include <stdint.h>
#include <darling/emulation/common/linux_abi.h>

// Linux statx has a fixed 256-byte ABI, with mount ID at byte 144.
LINUX_ABI_BEGIN
struct attribute_mount_statx {
	uint32_t mask;
	unsigned char unused[140];
	uint64_t mount_id;
	unsigned char remainder[104];
};
LINUX_ABI_END
_Static_assert(sizeof(struct attribute_mount_statx) == 256, "Linux statx size");
_Static_assert(offsetof(struct attribute_mount_statx, mount_id) == 144, "Linux mount ID offset");

#endif
