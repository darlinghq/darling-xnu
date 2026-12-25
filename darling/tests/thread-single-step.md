# Single-step: ARM_DEBUG_STATE64 SS and x86_64 TF

Build `thread-single-step.c` as an arm64 Darwin executable against libSystem with the configured Darling toolchain and run it under Darling as root (it needs `task_for_pid()` of its own child). No display is needed. It also builds for x86_64 (below); on other architectures it prints a note and passes.

The program is the debugger of a forked child. It takes the child's task port, puts its own port on the child's `EXC_MASK_BREAKPOINT` exceptions (`EXCEPTION_DEFAULT | MACH_EXCEPTION_CODES`) and lets the child run short assembly sequences that each start with a `BRK`. For each one it gets the `BRK`'s `EXC_BREAKPOINT`, moves the pc past it, sets the registers the next instruction depends on, sets `MDSCR_EL1.SS` with `thread_set_state(ARM_DEBUG_STATE64)` and replies. This is what debugserver does for lldb's `stepi`, `next` and `step`.

| Stepped instruction | Set before the step | Expected stop |
|---------------------|---------------------|---------------|
| `nop` | nothing | the next instruction |
| `cbz x0, target` | x0 = 0 | the target |
| the same | x0 = 1 | the next instruction |
| `b.eq target` | Z set | the target |
| the same | Z clear | the next instruction |
| `cbnz x0, .` (to itself) | x0 = 0 | the next instruction |
| the same | x0 = 1 | the branch itself; the debugger then clears x0 and it falls through with no further exception |
| `svc #0` making a Linux `read()` that blocks | the debugger maps memory into the child (`mach_vm_allocate()`, which Darling performs in the child's stepped thread) and then writes the byte the read waits for | the next instruction |
| a `nop; nop; cbz x0, back` loop the child spins in with x0 = 0, stopped with `thread_suspend()` (pc read with `thread_get_state`), SS set, `thread_resume()` | nothing; after the stop x0 = 1 lets it leave the loop | the next instruction, or the loop head when it was stopped on the `cbz` |

A `BRK` stop is `EXC_BREAKPOINT` with `EXC_ARM_BREAKPOINT` (1) and either 0 (Darling) or the `BRK`'s pc (XNU, `sleh.c`). Every step stop must be one `EXC_BREAKPOINT` with exactly two codes, `EXC_ARM_BREAKPOINT` (1) and 0, at the expected pc, and `MDSCR_EL1.SS` must read back clear. After the last step no exception may arrive for 2 seconds and the child must exit 0 (the read got the byte).

The expected values come from XNU's public source (`osfmk/arm64/sleh.c` `handle_sw_step_debug()`: SS cleared and `EXC_BREAKPOINT {1, 0}`; `osfmk/arm64/status.c`: SS kept on set) and the Arm Architecture Reference Manual. They were not compared with a macOS run.

On x86_64 the child runs `int3; nop; nop; ret`. On the `INT3` (`EXC_I386_BPT`, the pc already after it) the debugger sets TF (0x100) in `rflags` with `thread_set_state(x86_THREAD_STATE64)` and replies; the thread must stop once with `EXC_BREAKPOINT {EXC_I386_SGL (1), 0}` after the `nop`; the debugger clears TF and the child exits with no further exception (`osfmk/i386/trap.c`). TF reaches the CPU through the signal frame, so this passes with or without the arm64 change.

On arm64, before darlingserver accepts SS, `thread_set_state(ARM_DEBUG_STATE64)` returns `KERN_NOT_SUPPORTED` (46) and the test prints `FAIL thread single-step` and exits 1. A successful run prints `PASS thread single-step`.
