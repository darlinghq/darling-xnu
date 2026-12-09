# ARM_DEBUG_STATE64: hardware breakpoints and watchpoints

Build `arm64-debug-state.c` as an arm64 Darwin executable against libSystem with the configured Darling toolchain and run it under Darling. No display is needed. On other architectures it prints a note and passes.

The program arms its own debug registers with `thread_set_state(mach_thread_self(), ARM_DEBUG_STATE64, ...)`. A handler thread receives the exceptions on the thread's exception port (`EXC_MASK_BREAKPOINT`, `MACH_EXCEPTION_CODES`), as a debugger does: it reads the state of the stopped thread, writes it back with every register disarmed, and replies `KERN_SUCCESS`; the thread then carries on.

## State handling (no exception involved)

| Step | Expected |
|------|----------|
| first `thread_get_state` | all zero |
| `bcr` with the context ID type bit (21), or `bcr`/`wcr` with the linked bit (20) | `KERN_PROTECTION_FAILURE`, state unchanged |
| count of `ARM_DEBUG_STATE64_COUNT - 1` | `KERN_INVALID_ARGUMENT` |
| registers with no enable bit set | accepted, reads back as all zero |
| `bvr[5]` = function address `\| 3`, `bcr[5]` = enable, BAS 0xf, SSC, HMC | `bvr[5]` = the address, `bcr[5]` = enable, BAS 0xf and privilege EL0 (bits 2:1 = 2); `bcr`/`wcr` of every other register read as `2 << 1` |

## Exceptions

| Armed | Access | Expected |
|-------|--------|----------|
| breakpoint on a function of the test (`bvr`/`bcr`, BAS 0xf) | call it | `EXC_BREAKPOINT`, two codes: `EXC_ARM_BREAKPOINT` (1) and the function's address; the call then returns normally; calling it again with the register disarmed raises nothing |
| write watchpoint on bytes 4..7 of an 8 byte aligned pair (`wvr` = the pair, BAS 0xf0, LSC store) | a store to the first word, a load of the second | nothing |
| the same | a store to the second word | `EXC_BREAKPOINT`, codes `EXC_ARM_DA_DEBUG` (0x102) and the second word's address; the store completes |
| load watchpoint on bytes 0..3 (BAS 0x0f, LSC load) | a store to the first word | nothing |
| the same | a load of the first word | `EXC_BREAKPOINT`, `EXC_ARM_DA_DEBUG` and the first word's address; the load returns the stored value |
| a breakpoint in register 15 and a watchpoint in register 0 | call the function | the breakpoint triggers |

The expected values come from XNU's public source (`osfmk/arm64/status.c`, `osfmk/arm64/sleh.c`) and the ARM Architecture Reference Manual register layouts. They were not compared with a macOS run.

On Apple hardware the watchpoint exception is taken before the access completes; the test only looks at the values after the exception, so it does not depend on whether the host reports a watchpoint hit before or after the access (not established). XNU reports the exact accessed address in the second code; Darling reports the first watched byte, which is the same address here because every access in the test starts at the first watched byte.

An armed register triggers every time the thread runs into it, as on hardware; the test's handler disarms it before it replies.

A successful run prints `PASS exception delivery of hardware breakpoints and watchpoints`.
