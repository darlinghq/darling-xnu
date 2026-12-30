// Compile-only: the HOST_VM_INFO64 revision counts of the real host_info.h and
// vm_statistics.h, as C and C++. See run-vm-info-counts-host.sh.
#include <mach/host_info.h>

#ifdef __cplusplus
#define CHECK(c) static_assert(c, #c)
#else
#define CHECK(c) _Static_assert(c, #c)
#endif

// <stddef.h> is deliberately not included: the counts must work without it.
CHECK(HOST_VM_INFO64_REV0_COUNT == 24);
CHECK(HOST_VM_INFO64_REV1_COUNT == 38);
CHECK(HOST_VM_INFO64_REV2_COUNT == 40);
CHECK(HOST_VM_INFO64_REV3_COUNT == 62);
CHECK(HOST_VM_INFO64_COUNT == 62);
CHECK(HOST_VM_INFO64_LATEST_COUNT == 62);
