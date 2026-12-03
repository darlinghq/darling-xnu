# TSD base read on arm64

`tsd-base-slot.c` tests `sys_thread_get_tsd_base()` of the arm64 `libsystem_kernel`, which every `_os_tsd_get_base()`
(malloc, pthread mutexes, `pthread_getspecific`, Objective-C, CoreFoundation) calls. It is not a system call: Linux
owns both thread registers, so the Darwin TSD base of each thread is kept in a table keyed by the Linux thread pointer,
and, when the loader announced one (`darling_tsd_slot_offset=`), in a TLS slot of the thread that the shared cache's
rewritten `TPIDRRO_EL0` reads use. A call reads the slot when it has the base and falls back to the table.

The test includes `tls.c` and plays the loader with a `__thread` variable, so it runs on an arm64 Linux host with no
Darling build and no darlingserver:

    darling/tests/run-tsd-base-slot.sh [source-root]
    darling/tests/run-tsd-base-slot.sh --bench [source-root]

`source-root` is a checkout or a `git archive` of another revision. `--bench` prints the cost of a call: 1.69 ns before
the slot read, 1.35 ns after, on the host this was written on.

It covers:
- the table alone before the loader announces the slot, then the slot published for the thread that announces it;
- a read that must not consult the table once the slot has the base (the table entry is overwritten and restored);
- 200 threads alive at once, each with its own base, reading it 1000 times, and 300 threads one after another, which
  reuse thread pointers; the TLS block of a new thread starts clear;
- a signal handler, and a forked child that keeps its base and sets another.

Expected output: `PASS tsd base slot`.
