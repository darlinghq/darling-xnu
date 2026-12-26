// Copyright (C) 2026 Lubos Dolezel
#ifndef DARLING_EMULATION_MACH_MSG_ORDER_H
#define DARLING_EMULATION_MACH_MSG_ORDER_H

#include <mach/message.h>
#include <stdbool.h>
#include <darling/emulation/common/linux_abi.h>

#ifdef LINUX_ABI_GUEST_BIG_ENDIAN

// darlingserver reads and writes the parts of a Mach message that the kernel interprets (the header, the descriptors,
// the port names of out-of-line port arrays and the trailer) in its own byte order, little-endian. A big-endian task
// converts them in its buffer before a send, back after it, and after a receive. The body is left as it is: MIG
// tells the order of its data with the NDR record. The exception is the kernel's own notifications, which receivers
// read directly: their scalar word is converted after a receive.

// The message the task sends, of send_size bytes: from the task's order to the server's
void mach_msg_order_send(mach_msg_header_t* msg, mach_msg_size_t send_size);

// The same message after the send, back to the task's order. When sent is true,
// out-of-line port arrays marked deallocate may already have been unmapped by the server.
void mach_msg_order_unsend(mach_msg_header_t* msg, mach_msg_size_t send_size, bool sent);

// The size (and local port when identity is true) of a message too large for the receive buffer (MACH_RCV_LARGE)
void mach_msg_order_header(mach_msg_header_t* msg, mach_msg_size_t rcv_size, bool identity);

// A received message, with its trailer: from the server's order to the task's
void mach_msg_order_received(mach_msg_header_t* msg, mach_msg_size_t rcv_size);

#endif

#endif // DARLING_EMULATION_MACH_MSG_ORDER_H
