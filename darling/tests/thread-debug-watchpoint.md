# Hardware watchpoints through the debug state

`thread-debug-watchpoint.c` arms watchpoints and an execute breakpoint with `thread_set_state(x86_DEBUG_STATE64/32)`
and `task_set_state`, as lldb's debugserver does, and catches the hits on an exception port. It covers the exception
(`EXC_BREAKPOINT`, `EXC_I386_SGL`, subcode 0), dr6 (`0xffff0ff0` plus the bit of the slot that hit), write and
read/write conditions, lengths 1, 2, 4 and 8, several slots, per-thread state, task-wide state for new threads,
disarming, and what `thread_set_state` refuses (the I/O condition, an address beyond the user address space).

Build it for both architectures (host clang and ld64, Darling's SDK) and run it in Darling:

```
clang -target x86_64-apple-macos10.13 -isysroot $SDK -O1 -o tdw64 darling/tests/thread-debug-watchpoint.c
clang -target i386-apple-macos10.13 -isysroot $SDK -O1 -o tdw32 darling/tests/thread-debug-watchpoint.c
darling shell /Volumes/SystemRoot$PWD/tdw64
darling shell /Volumes/SystemRoot$PWD/tdw32
```

It prints `PASS: ...` on macOS 26.7.3 and 10.14.4 (x86_64), and in Darling where the host lets darlingserver open
perf hardware breakpoint events (`kernel.perf_event_paranoid` 2 or lower). Without them, the first arming fails
(`kr 46`, `KERN_NOT_SUPPORTED`) and darlingserver's log says why.
