/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (C) 2026 Lubos Dolezel */
#pragma once

int route_socket_open(int type, int protocol);

// Number of descriptors known to be PF_ROUTE sockets; route_socket_written()
// returns at once while it is zero.
extern volatile int route_socket_fd_count;

// Called after a message was written to fd (write, writev, send, sendto,
// sendmsg). If fd is a PF_ROUTE socket, returns once darlingserver has
// answered everything written to it so far, so that the answer can be read
// right away, as on macOS, where the kernel answers within write(2).
void route_socket_written(int fd);

// Descriptor bookkeeping: close (called before the descriptor is closed) and
// dup/dup2/F_DUPFD (called after newfd was created).
void route_socket_close(int fd);
void route_socket_dup(int oldfd, int newfd);
