/* Copyright (C) 2026 Lubos Dolezel */
#ifndef DARLING_EMULATION_LOCAL_PEERCRED_H
#define DARLING_EMULATION_LOCAL_PEERCRED_H

// local_peercred_get() returns this for a socket that isn't local (AF_UNIX)
#define LOCAL_PEERCRED_NOT_LOCAL 1

// getsockopt(fd, SOL_LOCAL, optname) for LOCAL_PEERCRED, LOCAL_PEERPID, LOCAL_PEEREPID and LOCAL_PEERTOKEN: 0 or a
// negative BSD errno.
long local_peercred_get(int fd, int optname, void* optval, int* optlen);

#endif
