#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <sys/sysctl.h>
#include <mach/machine.h>

#define CHECK(expr) do { \
	if (!(expr)) { \
		fprintf(stderr, "FAIL line %d: %s (errno=%d)\n", __LINE__, #expr, errno); \
		return 1; \
	} \
} while (0)

int main(void)
{
	int cpufamily = 0;
	size_t len = sizeof(cpufamily);
	CHECK(sysctlbyname("hw.cpufamily", &cpufamily, &len, NULL, 0) == 0);
	CHECK(len == sizeof(int));
#if defined(__aarch64__) || defined(__arm64__)
	CHECK((uint32_t)cpufamily == (uint32_t)CPUFAMILY_ARM_FIRESTORM_ICESTORM);
#elif defined(__x86_64__) || defined(__i386__)
	CHECK((uint32_t)cpufamily == (uint32_t)CPUFAMILY_INTEL_SKYLAKE);
#else
	CHECK((uint32_t)cpufamily == (uint32_t)CPUFAMILY_UNKNOWN);
#endif

	size_t probe_len = 0;
	CHECK(sysctlbyname("hw.cpufamily", NULL, &probe_len, NULL, 0) == 0);
	CHECK(probe_len == sizeof(int));

	char tiny = 0;
	size_t tiny_len = sizeof(tiny);
	errno = 0;
	CHECK(sysctlbyname("hw.cpufamily", &tiny, &tiny_len, NULL, 0) == -1 && errno == ENOMEM);

	int write_val = 1;
	errno = 0;
	CHECK(sysctlbyname("hw.cpufamily", NULL, NULL, &write_val, sizeof(write_val)) == -1 && errno == EPERM);
	errno = 0;
	CHECK(sysctlbyname("hw.cpufamily", NULL, &probe_len, &write_val, sizeof(write_val)) == -1 && errno == EPERM);

	int vasize = 0;
#if defined(__aarch64__) || defined(__arm64__) || defined(__x86_64__)
	len = sizeof(vasize);
	CHECK(sysctlbyname("machdep.virtual_address_size", &vasize, &len, NULL, 0) == 0);
	CHECK(len == sizeof(int));
#if defined(__aarch64__) || defined(__arm64__)
	CHECK(vasize == 47);
#else
	CHECK(vasize == 48);
#endif

	probe_len = 0;
	CHECK(sysctlbyname("machdep.virtual_address_size", NULL, &probe_len, NULL, 0) == 0);
	CHECK(probe_len == sizeof(int));

	tiny_len = sizeof(tiny);
	errno = 0;
	CHECK(sysctlbyname("machdep.virtual_address_size", &tiny, &tiny_len, NULL, 0) == -1 && errno == ENOMEM);

	errno = 0;
	CHECK(sysctlbyname("machdep.virtual_address_size", NULL, NULL, &write_val, sizeof(write_val)) == -1 && errno == EPERM);
	errno = 0;
	CHECK(sysctlbyname("machdep.virtual_address_size", NULL, &probe_len, &write_val, sizeof(write_val)) == -1 && errno == EPERM);
#else
	len = sizeof(vasize);
	errno = 0;
	CHECK(sysctlbyname("machdep.virtual_address_size", &vasize, &len, NULL, 0) == -1 && errno == ENOENT);
#endif

	printf("sysctl-cpufamily-vasize passed (cpufamily=0x%x vasize=%d)\n", (unsigned)cpufamily, vasize);
	return 0;
}
