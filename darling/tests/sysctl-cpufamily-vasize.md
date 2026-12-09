# hw.cpufamily and machdep.virtual_address_size sysctl regression

Compile `sysctl-cpufamily-vasize.c` as a Darwin executable linked against
`libSystem` and run inside Darling (`darling shell`).

On baseline `darling-xnu`, both `sysctlbyname("hw.cpufamily", ...)` and
`sysctlbyname("machdep.virtual_address_size", ...)` fail with `ENOENT` (`2`).
With the change, `hw.cpufamily` returns `0` with `sizeof(int)` (the `CPUFAMILY_*`
constant of the architecture; on x86 the Skylake family, which is what the macOS
10.14.4 and 26.7.3 Intel systems checked report) and rejects write attempts
(`EPERM`). `machdep.virtual_address_size` exists on arm64 only (`47`); on x86_64
it stays `ENOENT`, as on both Intel Macs checked.

Specification: Apple's published `osfmk/mach/machine.h`, `bsd/kern/kern_mib.c`,
and `bsd/dev/arm64/sysctl.c` (rung 1).
