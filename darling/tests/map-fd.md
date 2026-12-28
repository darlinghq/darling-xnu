# map_fd

Build `map-fd.c` as a Darwin executable against libSystem with the configured Darling toolchain and run it under Darling. No display is needed.

`map_fd` is declared in `<libc.h>`. Current macOS no longer exports it (checked on 26.7.3 and 10.14.4), so the test cannot run natively there; it follows `map_fd` in the XNU sources of xnu-1699. A successful run prints `PASS: map_fd`.
