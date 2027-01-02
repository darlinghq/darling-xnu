// Copyright (C) 2027 Lubos Dolezel
// sysctl kern.clockrate returns a struct clockinfo with the values macOS reports (black-box observation on macOS
// 10.14.4 and 26.7.3). The answer to a buffer that is too small is that of macOS 10.14.4. Prints PASS and exits 0.
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/sysctl.h>
#include <sys/time.h>
#include <sys/types.h>

static int failures;

static void check(int line, int ok)
{
	if (!ok)
	{
		printf("FAIL line %d (errno %d)\n", line, errno);
		failures++;
	}
}
#define CHECK(x) check(__LINE__, (x))

static void checkValues(const struct clockinfo* ci)
{
	CHECK(ci->hz == 100);
	CHECK(ci->tick == 10000);
	CHECK(ci->tickadj == 0);
	CHECK(ci->stathz == 100);
	CHECK(ci->profhz == 100);
}

int main(void)
{
	struct clockinfo ci;
	size_t length = sizeof(ci);
	int mib[2] = { CTL_KERN, KERN_CLOCKRATE };

	memset(&ci, 0xff, sizeof(ci));
	CHECK(sysctl(mib, 2, &ci, &length, NULL, 0) == 0);
	CHECK(length == sizeof(ci));
	checkValues(&ci);

	memset(&ci, 0xff, sizeof(ci));
	length = sizeof(ci);
	CHECK(sysctlbyname("kern.clockrate", &ci, &length, NULL, 0) == 0);
	checkValues(&ci);

	length = 0;
	CHECK(sysctlbyname("kern.clockrate", NULL, &length, NULL, 0) == 0);
	CHECK(length == sizeof(ci));

	int name[CTL_MAXNAME];
	size_t count = CTL_MAXNAME;
	CHECK(sysctlnametomib("kern.clockrate", name, &count) == 0);
	CHECK(count == 2 && name[0] == CTL_KERN && name[1] == KERN_CLOCKRATE);

	length = 4;
	CHECK(sysctlbyname("kern.clockrate", &ci, &length, NULL, 0) == 0);
	CHECK(length == 0);

	errno = 0;
	CHECK(sysctlbyname("kern.clockrate", NULL, NULL, &ci, sizeof(ci)) == -1 && errno == EPERM);

	if (failures != 0)
		return 1;
	puts("PASS");
	return 0;
}
