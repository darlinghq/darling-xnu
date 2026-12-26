// Compile-only: darling/commpage_caps.h defines its bits for x86 comm pages
// only, as C and C++. See run-commpage-caps-host.sh.
#include <darling/commpage_caps.h>

#ifdef __cplusplus
#define CHECK(c) static_assert(c, #c)
#else
#define CHECK(c) _Static_assert(c, #c)
#endif

#if defined(__x86_64__) || defined(__i386__)
CHECK(DARLING_COMMPAGE_CAP_PPC_GUEST == 1ULL << 61);
CHECK(DARLING_COMMPAGE_CAP_ARM64_GUEST == 1ULL << 60);
#elif defined(DARLING_COMMPAGE_CAP_PPC_GUEST) || defined(DARLING_COMMPAGE_CAP_ARM64_GUEST)
#error "these bits are kHasFeatSME2p1 and kHasFeatSME2 in the arm64 comm page"
#endif
