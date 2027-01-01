#ifndef _BOOTTIME_H
#define _BOOTTIME_H

// The boot time that kern.boottime and the commpage give: the host's boot
// time (the btime of /proc/stat) in whole seconds. See boottime.c.

// Stores the boot time in *seconds; returns 0 or a negative Linux errno.
int boottime_seconds(unsigned long* seconds);

// Called with the seconds of each wall-clock time that gettimeofday() reads:
// once per new second, checks that the commpage still has the boot time.
void boottime_commpage_tick(long seconds);

#endif // _BOOTTIME_H
