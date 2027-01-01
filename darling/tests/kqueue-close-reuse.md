# kqueue registrations and reused descriptor numbers

`kqueue-close-reuse.c` checks that a registration made on a descriptor number is not lost when the same number was just closed by `close()` or replaced by `dup2()`. It uses only public POSIX and kqueue calls.

Build it as a Darwin executable against libSystem with the configured Darling toolchain and run it in a guest:

```
cc -o kqueue-close-reuse darling/tests/kqueue-close-reuse.c
./kqueue-close-reuse
```

Cases, each printing `<name>: lost N of M` (the exit status is 1 and the last line `FAIL` if any lost an event):

- `closers`: 3 threads loop `close(socket())` while the main thread creates a listener, registers `EVFILT_READ`, connects and waits 300 ms for the event, 500 times.
- `dup2`: a listener registered on fd N is replaced by `dup2(other_listener, N)`; a connection to the other listener must be reported against N.
- `dup2-bad-source`: `dup2()` from a closed descriptor fails with `EBADF` and leaves the registration of the target alone.
- `dup2-same`: `dup2(fd, fd)` leaves the registration alone.
- `kqueue`: closing a kqueue that another kqueue watches removes that registration (`EV_DELETE` fails with `ENOENT`), and a listener that gets the number can be registered with a kqueue that watched it. Not yet run in a guest; `run-close-kqueue-host.sh` checks the `close()` side on the host.

Guest runs on a clone of a slot with darlingserver 6133d56, libkqueue 3ac3c83 and darling-xnu bd9c03a; only `close.c` and `dup2.c` differ between the two libsystem_kernel builds (control = parent of the fix, fixed = this branch's `close.c` and `dup2.c`). Both runs used the same two library builds, run four times.

| Case | Without the fix | With the fix |
|---|---|---|
| `closers` | lost 59, 9, 86 and 90 of 500 (four runs) | lost 0 of 500 (four runs) |
| `dup2` | lost 1 of 1 (four runs) | lost 0 of 1 (four runs) |
| `dup2-bad-source` | lost 0 of 1 (last run) | lost 0 of 1 (last run) |
| `dup2-same` | lost 0 of 1 (four runs) | lost 0 of 1 (four runs) |

`dup2-bad-source` and `dup2-same` pass on both builds; they guard the failure and no-op paths of the change. `closers` is a stress test of a window of a few microseconds, so the control's count varies from run to run, but it was never 0 in four runs. `dup2` is deterministic.
