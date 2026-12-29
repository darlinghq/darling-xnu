# Inline rseq CPU number read on arm64

`cpu-number-inline.c` is a guest test of `_os_cpu_number()` in `libsyscall/os/tsd.h` on arm64. Darwin code reads the
current CPU number with it (most frequently inside `libsystem_malloc` on every allocation and free), and it previously
called `sys_thread_get_rseq_cpu_id_offset()` in `libsystem_kernel` on every call. `libsystem_kernel` now exports the
offset directly as `__darling_rseq_cpu_id_offset` (0 when rseq is unavailable), matching `__darling_tsd_slot_offset`,
so `_os_cpu_number()` reads the offset in place and keeps `sys_thread_get_rseq_cpu_id_offset()` for ABI compatibility.

Build it as a Darwin arm64 executable that includes this tree's `os/tsd.h`, and run it in the guest:

    clang -target aarch64-apple-darwin20 -DDARLING -I libsyscall -I <dir with darling/emulation -> darling/src/libsystem_kernel/emulation/include> \
        -o cpu-number-inline darling/tests/cpu-number-inline.c -Wl,-undefined,dynamic_lookup
    ./cpu-number-inline
    ./cpu-number-inline --bench

It needs a `libsystem_kernel` that exports `__darling_rseq_cpu_id_offset` (this change), and covers:
- main thread, zero-offset fallback to `__NR_getcpu`, 64 threads alive at once (20000 reads each), a signal handler,
  and a forked child plus a child thread;
- `--bench`: the cost of calling `sys_thread_get_rseq_cpu_id_offset()` versus the inline read of
  `__darling_rseq_cpu_id_offset`.

Expected output: `rseq offset <non-zero> (inline fast path active)` followed by `PASS cpu number inline` (a zero offset exercises only the `__NR_getcpu` fallback and does not prove the inline fast path).
