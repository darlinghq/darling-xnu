// Copyright (C) 2026 Lubos Dolezel
// kern.bootargs is a string node of kern that exists on macOS 10.14.4 and 26.7.3 (observed there with sysctl and
// sysctlbyname): it is reached by name and through sysctlnametomib, a size query answers the length of the string
// with its NUL, and the string and the size agree. Darling has no boot arguments, so the string is empty there.
// Usage: sysctl-kern-bootargs; prints PASS or FAIL.
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/sysctl.h>

static int failures;
#define CHECK(c, m) do { if (!(c)) { printf("FAIL %s\n", m); failures++; } } while (0)

int main(void)
{
	char byName[1024], byMib[1024];
	size_t nameLen = sizeof byName, mibLen = sizeof byMib, sizeQuery = 0;
	int mib[CTL_MAXNAME];
	size_t mibCount = CTL_MAXNAME;

	CHECK(sysctlbyname("kern.bootargs", byName, &nameLen, NULL, 0) == 0, "kern.bootargs by name");
	CHECK(memchr(byName, 0, nameLen) != NULL, "the string ends with a NUL");
	CHECK(nameLen == strlen(byName) + 1, "the length counts the NUL");

	CHECK(sysctlbyname("kern.bootargs", NULL, &sizeQuery, NULL, 0) == 0, "size query");
	CHECK(sizeQuery == nameLen, "the size query answers the length of the string with its NUL");

	CHECK(sysctlnametomib("kern.bootargs", mib, &mibCount) == 0, "sysctlnametomib");
	if (mibCount > 0 && sysctl(mib, (u_int) mibCount, byMib, &mibLen, NULL, 0) == 0)
		CHECK(mibLen == nameLen && strcmp(byMib, byName) == 0, "by MIB gives the same string");
	else
		CHECK(0, "kern.bootargs by MIB");

	if (nameLen > 1) {
		char small[1];
		size_t smallLen = sizeof small;
		CHECK(sysctlbyname("kern.bootargs", small, &smallLen, NULL, 0) == -1 && errno == ENOMEM,
		      "a buffer that is too small gives ENOMEM");
	}
	printf("%s\n", failures ? "FAIL" : "PASS");
	return failures != 0;
}
