# Clock reads through the host vDSO

Host-only test, no Darling build and no darlingserver needed. From the repository root:

```sh
darling/tests/run-vdso-clock.sh   # the vDSO entry point is found, agrees with the system call, and makes none
```

`run-vdso-clock.sh` cuts the vDSO code out of `clock_gettime.c` (everything between the declaration of
`_elfcalls` and the definition of `clock_gettime()`) and builds `vdso-clock.c` against it, with the host's
`dlopen`/`dlsym` as the loader interface. The test checks that `__darling_vdso_clock_gettime()` reads
CLOCK_MONOTONIC and CLOCK_REALTIME like the system call, never goes backwards, and leaves an unknown clock to the
system call. It then installs a seccomp filter that makes the clock_gettime system call fail with EPERM, shows
the raw system call is refused, and shows the vDSO read still works: it makes no system call.

It prints the time of a read. On an arm64 host (Linux 7.x, 8 CPUs) the vDSO read took about 41 ns and the system
call about 250 ns. Before the change, `mach_absolute_time()`, `clock_gettime()` and `gettimeofday()` on arm64
always made the system call, because the vDSO lookup was built for x86_64 only: the same test against that
revision fails every check that needs the entry point.

Pass a checkout, or a directory laid out like one that holds only `clock_gettime.c`, to run the test against
another revision. On a host that is neither x86_64 nor arm64 the vDSO code is not built and the test fails.
