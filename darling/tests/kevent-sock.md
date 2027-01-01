# EVFILT_SOCK

`kevent-sock.c` registers a TCP socket for `EVFILT_SOCK` (connection state changes) before connecting it to a
listener on loopback. Build it with the guest toolchain for x86_64 and i386 and run both under Darling; it prints
`PASS`, or names each failed check and exits 1. With an argument it also prints each event.

It checks that nothing is reported before `connect(2)`; that `NOTE_CONNECTED` comes once the connection is made,
with data `SOCKEV_CONNECTED`, and does not come again while nothing changes; that the peer closing its end gives
`NOTE_READCLOSED` together with `NOTE_CONNECTED`, which still holds; and that a refused connection comes with
`EV_EOF` and `NOTE_DISCONNECTED | NOTE_READCLOSED | NOTE_WRITECLOSED`, not connected, with `SO_ERROR` still
giving `ECONNREFUSED` afterwards.

macOS 26.7.3 (x86_64) gives these events (fflags 0x800, then 0x802, then 0x1007 with `EV_EOF`), and Darling gives
the same. One difference is not checked: for the refused connection macOS puts the socket error (`ECONNREFUSED`)
in data, while Darling puts 0, because reading the host socket's error would clear it.

Before the change the registration failed with `ENOSYS`, so the Network framework never learnt that a connection
had been made.
