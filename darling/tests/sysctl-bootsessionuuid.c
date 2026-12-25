// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Lubos Dolezel

#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/sysctl.h>

int main(void)
{
    const char name[] = "kern.bootsessionuuid";
    char uuid[37];
    size_t size = 0;
    if (sysctlbyname(name, NULL, &size, NULL, 0) != 0 || size != sizeof(uuid))
        return 1;
    if (sysctlbyname(name, uuid, &size, NULL, 0) != 0 || size != sizeof(uuid) || uuid[36] != '\0')
        return 2;

    for (size_t i = 0; i < sizeof(uuid) - 1; i++) {
        if (i == 8 || i == 13 || i == 18 || i == 23) {
            if (uuid[i] != '-')
                return 3;
        } else if (strchr("0123456789ABCDEF", uuid[i]) == NULL || uuid[i] == '\0') {
            return 3;
        }
    }

    char short_buffer[36];
    memset(short_buffer, '@', sizeof(short_buffer));
    size = sizeof(short_buffer);
    if (sysctlbyname(name, short_buffer, &size, NULL, 0) != -1 ||
            errno != ENOMEM || size != 0)
        return 4;
    for (size_t i = 0; i < sizeof(short_buffer); i++) {
        if (short_buffer[i] != '@')
            return 4;
    }

    if (sysctlbyname(name, NULL, NULL, uuid, sizeof(uuid)) != -1 || errno != EPERM)
        return 5;

    int mib[CTL_MAXNAME];
    size_t count = CTL_MAXNAME;
    char numeric_uuid[sizeof(uuid)];
    size = sizeof(numeric_uuid);
    if (sysctlnametomib(name, mib, &count) != 0 ||
            sysctl(mib, (unsigned int)count, numeric_uuid, &size, NULL, 0) != 0 ||
            size != sizeof(numeric_uuid) || memcmp(uuid, numeric_uuid, sizeof(uuid)) != 0)
        return 6;

    puts("PASS: named and numeric boot UUID agree");
    return 0;
}
