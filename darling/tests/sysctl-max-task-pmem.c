// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Lubos Dolezel

#include <errno.h>
#include <stdio.h>
#include <sys/sysctl.h>

int main(void)
{
    const char name[] = "kern.max_task_pmem";
    size_t size = 0;
    if (sysctlbyname(name, NULL, &size, NULL, 0) != 0 || size != sizeof(int))
        return 1;
    if (sysctlbyname(name, NULL, NULL, NULL, 0) != 0)
        return 2;

    int value = -1;
    if (sysctlbyname(name, &value, &size, NULL, 0) != 0 || size != sizeof(value) || value != 0)
        return 3;

    for (size_t capacity = 0; capacity < sizeof(value); capacity++) {
        value = -1;
        size = capacity;
        if (sysctlbyname(name, &value, &size, NULL, 0) != -1 ||
                errno != ENOMEM || size != 0 || value != -1)
            return 4;
    }

    value = 0;
    if (sysctlbyname(name, NULL, NULL, &value, sizeof(value)) != -1 || errno != EPERM)
        return 5;

    int mib[CTL_MAXNAME];
    size_t count = CTL_MAXNAME;
    if (sysctlnametomib(name, mib, &count) != 0 || count != 2)
        return 6;
    size = sizeof(value);
    value = -1;
    if (sysctl(mib, (unsigned int)count, &value, &size, NULL, 0) != 0 ||
            size != sizeof(value) || value != 0)
        return 7;

    puts("PASS: no per-task footprint limit, read-only int");
    return 0;
}
