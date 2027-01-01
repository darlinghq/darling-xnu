// SPDX-License-Identifier: GPL-3.0-or-later
#include <sys/sysctl.h>
#include <errno.h>
#include <stdio.h>

extern int memorystatus_get_level(int *level);

int main(void) {
    int level = -1;
    if (memorystatus_get_level(&level) != 0 || level < 0 || level > 100) {
        perror("memorystatus_get_level");
        return 1;
    }
    errno = 0;
    if (memorystatus_get_level(NULL) != -1 || errno != EFAULT)
        return 2;
    errno = 0;
    if (memorystatus_get_level((int *)1) != -1 || errno != EFAULT)
        return 3;

    const char *name = "kern.memorystatus_vm_pressure_level";
    size_t size = 0;
    if (sysctlbyname(name, NULL, &size, NULL, 0) != 0 || size != sizeof(int)) {
        perror(name);
        return 4;
    }
    int pressure = 0;
    // dispatch levels: normal 1, warning 2, critical 4
    if (sysctlbyname(name, &pressure, &size, NULL, 0) != 0 ||
        (pressure != 1 && pressure != 2 && pressure != 4))
        return 5;
    int mib[16];
    size_t count = 16;
    if (sysctlnametomib(name, mib, &count) != 0)
        return 6;
    int via_mib = 0;
    size = sizeof(via_mib);
    if (sysctl(mib, count, &via_mib, &size, NULL, 0) != 0 ||
        (via_mib != 1 && via_mib != 2 && via_mib != 4))
        return 7;
    size = 1;
    if (sysctlbyname(name, &pressure, &size, NULL, 0) != -1 || errno != ENOMEM)
        return 8;
    size = sizeof(int);
    if (sysctlbyname(name, &pressure, &size, &pressure, sizeof(pressure)) != -1 || errno != EPERM)
        return 9;
    printf("PASS: level=%d%% pressure=%d; bad pointers, sizing, numeric lookup, short buffer and denied writes\n", level, via_mib);
    return 0;
}
