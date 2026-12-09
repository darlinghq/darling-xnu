# hw.cpufamily and machdep.virtual_address_size sysctl regression

Compile `sysctl-cpufamily-vasize.c` as a Darwin executable linked against
`libSystem` and run inside Darling (`darling shell`).

On baseline `darling-xnu`, both `sysctlbyname("hw.cpufamily", ...)` and
`sysctlbyname("machdep.virtual_address_size", ...)` fail with `ENOENT` (`2`).
With the change, both return `0` with `sizeof(int)` (`47` on arm64, `48` on
x86_64 for `machdep.virtual_address_size`, and the matching `CPUFAMILY_*`
constant for `hw.cpufamily`), and reject undersized buffers (`ENOMEM`) and write
attempts (`EPERM`).

Specification: Apple's published `osfmk/mach/machine.h`, `bsd/kern/kern_mib.c`,
and `bsd/dev/arm64/sysctl.c` (rung 1).
