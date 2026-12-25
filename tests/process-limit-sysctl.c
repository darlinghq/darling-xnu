/* Copyright (C) 2026 Lubos Dolezel. */
#include <errno.h>
#include <stdio.h>
#include <sys/resource.h>
#include <sys/sysctl.h>
#include <unistd.h>

int main(void)
{
    size_t size = 0;
    int byName = 0;
    int byOID = 0;
    int mib[] = { CTL_KERN, KERN_MAXPROCPERUID };
    int sizeResult = sysctlbyname("kern.maxprocperuid", NULL, &size, NULL, 0);
    printf("size=%zu result=%d errno=%d\n", size, sizeResult, sizeResult ? errno : 0);
    size_t byNameSize = sizeof(byName);
    int nameResult = sysctlbyname("kern.maxprocperuid", &byName, &byNameSize, NULL, 0);
    printf("name value=%d size=%zu result=%d errno=%d\n", byName, byNameSize, nameResult, nameResult ? errno : 0);
    size_t byOIDSize = sizeof(byOID);
    int oidResult = sysctl(mib, 2, &byOID, &byOIDSize, NULL, 0);
    printf("oid value=%d size=%zu result=%d errno=%d\n", byOID, byOIDSize, oidResult, oidResult ? errno : 0);
    size_t shortSize = 1;
    unsigned char shortOutput = 0x7f;
    int shortResult = sysctlbyname("kern.maxprocperuid", &shortOutput, &shortSize, NULL, 0);
    int shortError = shortResult == -1 ? errno : 0;
    printf("short value=%d size=%zu result=%d errno=%d\n", shortOutput, shortSize, shortResult, shortError);

    struct rlimit limits;
    if (getrlimit(RLIMIT_NPROC, &limits) != 0)
        return 2;
    printf("nproc soft=%llu hard=%llu\n", (unsigned long long)limits.rlim_cur, (unsigned long long)limits.rlim_max);
    if (limits.rlim_cur > 512) {
        struct rlimit lower = limits;
        lower.rlim_cur = 512;
        if (setrlimit(RLIMIT_NPROC, &lower) != 0)
            return 3;
        int loweredValue = 0;
        size_t loweredSize = sizeof(loweredValue);
        int loweredResult = sysctlbyname("kern.maxprocperuid", &loweredValue, &loweredSize, NULL, 0);
        printf("after lowering soft value=%d result=%d\n", loweredValue, loweredResult);
        if (!nameResult && (loweredResult != 0 || loweredValue != byName))
            return 4;
    }

    return sizeResult || nameResult || oidResult || size != sizeof(int) ||
        byNameSize != sizeof(int) || byOIDSize != sizeof(int) || byName <= 0 ||
        byName != byOID || shortResult != -1 || shortError != ENOMEM ||
        shortSize != 0 || shortOutput != 0x7f;
}
