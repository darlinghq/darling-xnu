// Copyright (C) 2026 Lubos Dolezel
#include <darling/emulation/xnu_syscall/mach/impl/mach_msg_order.h>

#ifdef LINUX_ABI_GUEST_BIG_ENDIAN

#include <stddef.h>
#include <stdint.h>
#include <mach/notify.h>

// The descriptors of a 32-bit task are three 32-bit words. One of them holds the type, the disposition or the flags
// as 8- and 16-bit bit-fields: with the bit-field order of each architecture, these are at the same byte offsets in
// both, so that word is not converted. The type is the last byte of that word: the third word of a port descriptor,
// the second of the others.
#define DESCRIPTOR_WORDS 3
#define SECOND_WORD_TYPE_BYTE 7

static void swap_word(void* p)
{
	uint32_t* w = (uint32_t*) p;
	*w = __builtin_bswap32(*w);
}

static void swap_header(mach_msg_header_t* msg)
{
	linux_le32_array(msg, sizeof(*msg) / sizeof(uint32_t));
}

static bool fits(mach_msg_size_t used, mach_msg_size_t more, mach_msg_size_t size)
{
	return used <= size && more <= size - used;
}

// The type of a descriptor, in either byte order. The byte that holds the type of the other descriptors is, in a port
// descriptor (type 0), the low byte of its padding word in big-endian order, which is 0 as the kernel writes it; a
// sender that leaves garbage there is not supported.
static mach_msg_descriptor_type_t descriptor_type(const uint8_t* d)
{
	switch (d[SECOND_WORD_TYPE_BYTE])
	{
		case MACH_MSG_OOL_DESCRIPTOR:
		case MACH_MSG_OOL_PORTS_DESCRIPTOR:
		case MACH_MSG_OOL_VOLATILE_DESCRIPTOR:
		case MACH_MSG_GUARDED_PORT_DESCRIPTOR:
			return d[SECOND_WORD_TYPE_BYTE];
		default:
			return MACH_MSG_PORT_DESCRIPTOR;
	}
}

// Converts the descriptors and the port names of out-of-line port arrays. ports_before: the names of the arrays are
// in the task's order before the conversion (a send), or after it (a receive)
static void swap_descriptors(mach_msg_header_t* msg, mach_msg_size_t size, bool ports_before)
{
	mach_msg_body_t* body = (mach_msg_body_t*) (msg + 1);
	mach_msg_size_t used = sizeof(*msg) + sizeof(*body);

	if (!fits(sizeof(*msg), sizeof(*body), size))
		return;

	// the count is read in the task's order
	mach_msg_size_t count;
	if (ports_before)
	{
		count = body->msgh_descriptor_count;
		swap_word(body);
	}
	else
	{
		swap_word(body);
		count = body->msgh_descriptor_count;
	}

	uint8_t* d = (uint8_t*) (body + 1);
	for (mach_msg_size_t i = 0; i < count && fits(used, DESCRIPTOR_WORDS * 4, size); i++, d += DESCRIPTOR_WORDS * 4,
		used += DESCRIPTOR_WORDS * 4)
	{
		mach_msg_descriptor_type_t type = descriptor_type(d);
		uint32_t* words = (uint32_t*) d;

		switch (type)
		{
			case MACH_MSG_PORT_DESCRIPTOR:
				// name and padding: the bit-fields are in the third word
				swap_word(&words[0]);
				swap_word(&words[1]);
				break;
			case MACH_MSG_GUARDED_PORT_DESCRIPTOR:
				// context and name around the bit-fields
				swap_word(&words[0]);
				swap_word(&words[2]);
				break;
			case MACH_MSG_OOL_DESCRIPTOR:
			case MACH_MSG_OOL_VOLATILE_DESCRIPTOR:
				// address and size around the bit-fields
				swap_word(&words[0]);
				swap_word(&words[2]);
				break;
			case MACH_MSG_OOL_PORTS_DESCRIPTOR:
			{
				uint32_t address = words[0], ports = words[2];
				if (!ports_before)
				{
					address = __builtin_bswap32(address);
					ports = __builtin_bswap32(ports);
				}
				if (address != 0)
					linux_le32_array((void*) (uintptr_t) address, ports);
				swap_word(&words[0]);
				swap_word(&words[2]);
				break;
			}
			default:
				// a descriptor this does not know: what follows cannot be found
				return;
		}
	}
}

static void convert(mach_msg_header_t* msg, mach_msg_size_t size, bool to_server)
{
	if (msg == NULL || size < sizeof(*msg))
		return;

	mach_msg_bits_t bits;
	if (to_server)
	{
		bits = msg->msgh_bits;
		swap_header(msg);
	}
	else
	{
		swap_header(msg);
		bits = msg->msgh_bits;
	}

	if (bits & MACH_MSGH_BITS_COMPLEX)
		swap_descriptors(msg, size, to_server);
}

// The NDR record's integer representation, as MIG writes it (mach/ndr.h): its fifth byte
#define NDR_INT_REP_OFFSET 4
#define NDR_SIZE 8
#define NDR_INT_BIG 0
#define NDR_INT_LITTLE 1

// The kernel's notifications (mach/notify.h) whose body after the NDR record is one 32-bit word: the port name of a
// port-deleted, send-possible or dead-name notification, the make-send count of a no-senders one. darlingserver writes
// that word in its order and says so in the NDR record. On a ppc Mac the kernel writes it in the task's order, and
// receivers read these structures directly (mach_dead_name_notification_t and the others) more often than through
// a MIG server: the word is converted to the task's order and the record says big-endian, so that a MIG server with
// NDR conversion leaves it alone. A message that only has a notification's ID is told apart by its NDR record: a
// big-endian sender's says big-endian.
static void convert_notification(mach_msg_header_t* msg, mach_msg_size_t size)
{
	uint8_t* ndr = (uint8_t*) (msg + 1);

	if (size < sizeof(*msg) + NDR_SIZE + sizeof(uint32_t) || (msg->msgh_bits & MACH_MSGH_BITS_COMPLEX)
		|| msg->msgh_size != sizeof(*msg) + NDR_SIZE + sizeof(uint32_t))
		return;

	switch (msg->msgh_id)
	{
		case MACH_NOTIFY_PORT_DELETED:
		case MACH_NOTIFY_SEND_POSSIBLE:
		case MACH_NOTIFY_NO_SENDERS:
		case MACH_NOTIFY_DEAD_NAME:
			break;
		default:
			return;
	}

	if (ndr[NDR_INT_REP_OFFSET] != NDR_INT_LITTLE)
		return;
	swap_word(ndr + NDR_SIZE);
	ndr[NDR_INT_REP_OFFSET] = NDR_INT_BIG;
}

void mach_msg_order_send(mach_msg_header_t* msg, mach_msg_size_t send_size)
{
	convert(msg, send_size, true);
}

void mach_msg_order_unsend(mach_msg_header_t* msg, mach_msg_size_t send_size)
{
	convert(msg, send_size, false);
}

void mach_msg_order_header(mach_msg_header_t* msg)
{
	swap_header(msg);
}

void mach_msg_order_received(mach_msg_header_t* msg, mach_msg_size_t rcv_size)
{
	if (msg == NULL || rcv_size < sizeof(*msg))
		return;

	const mach_msg_size_t size = __builtin_bswap32(msg->msgh_size);
	convert(msg, size < rcv_size ? size : rcv_size, false);
	convert_notification(msg, size < rcv_size ? size : rcv_size);

	// the trailer follows the message, aligned to 4 bytes; its second word is its size
	const mach_msg_size_t trailer_offset = (size + 3) & ~3u;
	if (!fits(trailer_offset, sizeof(mach_msg_trailer_t), rcv_size))
		return;
	mach_msg_trailer_t* trailer = (mach_msg_trailer_t*) ((uint8_t*) msg + trailer_offset);
	mach_msg_size_t trailer_size = __builtin_bswap32(trailer->msgh_trailer_size);
	if (!fits(trailer_offset, trailer_size, rcv_size))
		trailer_size = rcv_size - trailer_offset;
	linux_le32_array(trailer, trailer_size / sizeof(uint32_t));
}

#endif
