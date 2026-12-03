# Inline TSD base read on arm64

`tsd-base-inline.c` is a guest test of `_os_tsd_get_base()` in `libsyscall/os/tsd.h` on arm64. Darwin code reads its
thread's TSD base with it (malloc and free, mutex locks, `pthread_getspecific`, Objective-C), and it used to call
`sys_thread_get_tsd_base()` of `libsystem_kernel` each time. When the loader has announced the TLS slot that holds the
base (`__darling_tsd_slot_offset`, the slot's offset from the thread pointer, `~0UL` if there is none), the header now
reads the slot in place and calls `sys_thread_get_tsd_base()` only when the slot is empty or unannounced (see
`tsd-base-slot.md` for the function).

Build it as a Darwin arm64 executable that includes this tree's `os/tsd.h`, and run it in the guest:

    clang -target aarch64-apple-darwin20 -DDARLING -I libsyscall -I <dir with darling/emulation -> darling/src/libsystem_kernel/emulation/include> \
        -o tsd-base-inline darling/tests/tsd-base-inline.c -Wl,-undefined,dynamic_lookup
    ./tsd-base-inline
    ./tsd-base-inline --bench

It needs a `libsystem_kernel` that exports `__darling_tsd_slot_offset` (this change), and covers:
- the main thread, 128 threads alive at once (20000 reads each) and a thread of a forked child: the inline read, the
  call, the thread's `pthread_t` in slot 0 and the errno pointer in its slot must all agree, and no two threads share
  a base;
- a signal handler;
- `--bench`: the cost of the call and of the inline read, in ns, from a function pointer so both pay the same loop.

Expected output: `PASS tsd base inline`.
