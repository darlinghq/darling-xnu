// A mach_msg2 send that fails after its rights were copied in leaves the message pseudo-received in the caller's
// buffer, as a mach_msg send does: the header dispositions become what the rights are now (MOVE_SEND for the
// destination, MOVE_SEND_ONCE for a made send-once reply right), and the rights the message moved are back in the
// task under the names written into the descriptors. The caller can send that buffer again. A send refused before
// its copyin leaves the buffer untouched.
//
// Observed on macOS 26.7.3 (x86_64): a complex message of 128 or 9728 bytes with two MOVE_SEND port descriptors,
// sent with MACH_SEND_TIMEOUT 0 to a full queue, returns MACH_SEND_TIMED_OUT; the buffer then has bits 0x80001211
// and new descriptor names (the old ones are gone), and sending the buffer again succeeds.
//
// Run it with no arguments, on macOS or in Darling.
#include <dlfcn.h>
#include <mach/mach.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef uint64_t msg2_option64_t;
#define MSG2_MSG_VECTOR 0x0000000100000000ull
#define MSG2_SEND_MQ_CALL 0x0000000400000000ull
typedef struct {
	mach_vm_address_t msgv_data;
	mach_vm_address_t msgv_rcv_addr;
	mach_msg_size_t msgv_send_size;
	mach_msg_size_t msgv_rcv_size;
} msg2_vector_t;

typedef mach_msg_return_t (*msg2_fn)(void*, msg2_option64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t);
static msg2_fn msg2_internal;

#define SHIFT_ARGS(lo, hi) ((uint64_t)(hi) << 32 | (uint32_t)(lo))
#define BIG 9728

typedef struct {
	mach_msg_header_t header;
	mach_msg_body_t body;
	mach_msg_port_descriptor_t desc[2];
	char data[BIG];
} message_t;

typedef struct {
	message_t m;
	mach_msg_max_trailer_t trailer;
} received_t;

static mach_port_t self;

static void expect(int condition, const char* what)
{
	if (!condition) {
		printf("FAIL: %s\n", what);
		exit(1);
	}
}

static void expect_rc(kern_return_t got, kern_return_t want, const char* what)
{
	if (got != want) {
		printf("FAIL: %s (got 0x%x, want 0x%x)\n", what, got, want);
		exit(1);
	}
}

// a send of the message in `m` through mach_msg2_internal, its header taken from the buffer as XNU's inline mach_msg2
// does; with `vector`, through a one-entry message vector
static mach_msg_return_t send2(message_t* m, mach_msg_size_t size, int vector)
{
	msg2_vector_t v = { .msgv_data = (mach_vm_address_t)(uintptr_t)m, .msgv_send_size = size };
	uint64_t options = MACH_SEND_MSG | MACH_SEND_TIMEOUT | MSG2_SEND_MQ_CALL;
	void* data = m;
	uint64_t bits_and_size = SHIFT_ARGS(m->header.msgh_bits, size);
	if (vector) {
		options |= MSG2_MSG_VECTOR;
		data = &v;
		bits_and_size = SHIFT_ARGS(m->header.msgh_bits, 1);
	}
	return msg2_internal(data, options, bits_and_size,
	    SHIFT_ARGS(m->header.msgh_remote_port, m->header.msgh_local_port),
	    SHIFT_ARGS(m->header.msgh_voucher_port, m->header.msgh_id), SHIFT_ARGS(m->body.msgh_descriptor_count, 0),
	    0, 0);
}

static mach_port_t receive_right(void)
{
	mach_port_t p = MACH_PORT_NULL;
	expect_rc(mach_port_allocate(self, MACH_PORT_RIGHT_RECEIVE, &p), KERN_SUCCESS, "allocate a port");
	return p;
}

// a name that holds only a send right, with one user reference: the port's receive right waits in a message on
// `holder`, so that moving the send right empties the name
static mach_port_t send_only(mach_port_t holder)
{
	mach_port_t p = receive_right();
	expect_rc(mach_port_insert_right(self, p, p, MACH_MSG_TYPE_MAKE_SEND), KERN_SUCCESS, "make a send right");
	struct {
		mach_msg_header_t header;
		mach_msg_body_t body;
		mach_msg_port_descriptor_t desc;
	} park = { 0 };
	park.header.msgh_bits = MACH_MSGH_BITS(MACH_MSG_TYPE_MAKE_SEND, 0) | MACH_MSGH_BITS_COMPLEX;
	park.header.msgh_size = sizeof park;
	park.header.msgh_remote_port = holder;
	park.body.msgh_descriptor_count = 1;
	park.desc.name = p;
	park.desc.disposition = MACH_MSG_TYPE_MOVE_RECEIVE;
	park.desc.type = MACH_MSG_PORT_DESCRIPTOR;
	expect_rc(mach_msg(&park.header, MACH_SEND_MSG, sizeof park, 0, MACH_PORT_NULL, 0, MACH_PORT_NULL), KERN_SUCCESS,
	    "park a receive right");
	return p;
}

static int send_refs(mach_port_t name)
{
	mach_port_type_t type = 0;
	mach_port_urefs_t refs = 0;
	if (mach_port_type(self, name, &type) != KERN_SUCCESS || type != MACH_PORT_TYPE_SEND) {
		return -1;
	}
	if (mach_port_get_refs(self, name, MACH_PORT_RIGHT_SEND, &refs) != KERN_SUCCESS) {
		return -1;
	}
	return (int)refs;
}

static void run(int vector, mach_msg_size_t size)
{
	char what[160];
	mach_port_t dest = receive_right(), holder = receive_right(), reply = receive_right();
	expect_rc(mach_port_insert_right(self, dest, dest, MACH_MSG_TYPE_MAKE_SEND), KERN_SUCCESS, "make a send right");
	expect_rc(mach_port_insert_right(self, holder, holder, MACH_MSG_TYPE_MAKE_SEND), KERN_SUCCESS, "make a send right");
	mach_port_limits_t limits = { .mpl_qlimit = 1 };
	expect_rc(mach_port_set_attributes(self, dest, MACH_PORT_LIMITS_INFO, (mach_port_info_t)&limits,
	    MACH_PORT_LIMITS_INFO_COUNT), KERN_SUCCESS, "limit the queue to one message");

	// fill the queue
	mach_msg_header_t filler = { .msgh_bits = MACH_MSGH_BITS(MACH_MSG_TYPE_COPY_SEND, 0), .msgh_size = sizeof filler,
		.msgh_remote_port = dest, .msgh_id = 1 };
	expect_rc(mach_msg(&filler, MACH_SEND_MSG | MACH_SEND_TIMEOUT, sizeof filler, 0, MACH_PORT_NULL, 0, MACH_PORT_NULL),
	    KERN_SUCCESS, "fill the queue");

	mach_port_t p1 = send_only(holder), p2 = send_only(holder);
	static message_t m;
	memset(&m, 0, sizeof m);
	m.header.msgh_bits = MACH_MSGH_BITS(MACH_MSG_TYPE_COPY_SEND, MACH_MSG_TYPE_MAKE_SEND_ONCE) | MACH_MSGH_BITS_COMPLEX;
	m.header.msgh_size = size;
	m.header.msgh_remote_port = dest;
	m.header.msgh_local_port = reply;
	m.header.msgh_id = 0x40000000;
	m.body.msgh_descriptor_count = 2;
	m.desc[0] = (mach_msg_port_descriptor_t){ .name = p1, .disposition = MACH_MSG_TYPE_MOVE_SEND, .type = MACH_MSG_PORT_DESCRIPTOR };
	m.desc[1] = (mach_msg_port_descriptor_t){ .name = p2, .disposition = MACH_MSG_TYPE_MOVE_SEND, .type = MACH_MSG_PORT_DESCRIPTOR };
	const size_t data_size = size - offsetof(message_t, data);
	memset(m.data, 0x5a, data_size);

	snprintf(what, sizeof what, "%s send of %u bytes to a full queue times out", vector ? "a vector" : "a plain", size);
	expect_rc(send2(&m, size, vector), MACH_SEND_TIMED_OUT, what);

	// the buffer holds the pseudo-received message
	expect(MACH_MSGH_BITS_REMOTE(m.header.msgh_bits) == MACH_MSG_TYPE_MOVE_SEND,
	    "the destination disposition is MOVE_SEND after the failed send");
	expect(MACH_MSGH_BITS_LOCAL(m.header.msgh_bits) == MACH_MSG_TYPE_MOVE_SEND_ONCE,
	    "the reply disposition is MOVE_SEND_ONCE after the failed send");
	expect(m.header.msgh_bits & MACH_MSGH_BITS_COMPLEX, "the message is still complex");
	expect(m.header.msgh_remote_port == dest, "the destination name is unchanged");
	expect(MACH_PORT_VALID(m.header.msgh_local_port), "the reply field names the send-once right");
	expect(m.header.msgh_id == 0x40000000 && m.body.msgh_descriptor_count == 2, "the id and descriptor count are kept");
	for (int i = 0; i < 2; i++) {
		snprintf(what, sizeof what, "descriptor %d names a send right with one reference after the failed send", i);
		expect(m.desc[i].disposition == MACH_MSG_TYPE_MOVE_SEND && send_refs(m.desc[i].name) == 1, what);
	}
	expect(m.data[0] == 0x5a && m.data[data_size - 1] == 0x5a, "the inline data is kept");

	// drain the queue and send the buffer again
	static received_t in;
	expect_rc(mach_msg(&in.m.header, MACH_RCV_MSG | MACH_RCV_TIMEOUT, 0, sizeof in, dest, 0, MACH_PORT_NULL),
	    KERN_SUCCESS, "drain the filler");
	snprintf(what, sizeof what, "the %s buffer of the failed send can be sent again", vector ? "vector" : "plain");
	expect_rc(send2(&m, size, vector), KERN_SUCCESS, what);

	memset(&in, 0, sizeof in);
	expect_rc(mach_msg(&in.m.header, MACH_RCV_MSG | MACH_RCV_TIMEOUT, 0, sizeof in, dest, 0, MACH_PORT_NULL),
	    KERN_SUCCESS, "receive the message sent again");
	expect(in.m.header.msgh_id == 0x40000000 && in.m.header.msgh_size == size, "the message arrives whole");
	expect(MACH_MSGH_BITS_REMOTE(in.m.header.msgh_bits) == MACH_MSG_TYPE_PORT_SEND_ONCE, "it carries the send-once reply right");
	expect(in.m.data[0] == 0x5a && in.m.data[data_size - 1] == 0x5a, "its inline data arrives");

	// the rights it carries are the original ports: their parked receive rights join the received send rights
	for (int i = 0; i < 2; i++) {
		struct {
			mach_msg_header_t header;
			mach_msg_body_t body;
			mach_msg_port_descriptor_t desc;
			mach_msg_max_trailer_t trailer;
		} park;
		expect_rc(mach_msg(&park.header, MACH_RCV_MSG | MACH_RCV_TIMEOUT, 0, sizeof park, holder, 0, MACH_PORT_NULL),
		    KERN_SUCCESS, "take a parked receive right back");
		expect(park.desc.name == in.m.desc[i].name, "a received send right names one of the original ports");
	}

	// the send-once reply right reaches the reply port
	mach_msg_header_t answer = { .msgh_bits = MACH_MSGH_BITS(MACH_MSG_TYPE_MOVE_SEND_ONCE, 0), .msgh_size = sizeof answer,
		.msgh_remote_port = in.m.header.msgh_remote_port, .msgh_id = 2 };
	expect_rc(mach_msg(&answer, MACH_SEND_MSG, sizeof answer, 0, MACH_PORT_NULL, 0, MACH_PORT_NULL), KERN_SUCCESS,
	    "answer through the send-once right");
	expect_rc(mach_msg(&in.m.header, MACH_RCV_MSG | MACH_RCV_TIMEOUT, 0, sizeof in, reply, 0, MACH_PORT_NULL),
	    KERN_SUCCESS, "the answer reaches the reply port");
	expect(in.m.header.msgh_id == 2, "the answer is the one sent");

	// a send refused at copyin leaves the buffer as it was
	mach_port_t gone = send_only(holder);
	expect_rc(mach_port_deallocate(self, gone), KERN_SUCCESS, "release a send right");
	memset(&m, 0, sizeof m);
	m.header.msgh_bits = MACH_MSGH_BITS(MACH_MSG_TYPE_COPY_SEND, MACH_MSG_TYPE_MAKE_SEND_ONCE) | MACH_MSGH_BITS_COMPLEX;
	m.header.msgh_size = size;
	m.header.msgh_remote_port = dest;
	m.header.msgh_local_port = reply;
	m.header.msgh_id = 3;
	m.body.msgh_descriptor_count = 2;
	m.desc[0] = (mach_msg_port_descriptor_t){ .name = send_only(holder), .disposition = MACH_MSG_TYPE_MOVE_SEND, .type = MACH_MSG_PORT_DESCRIPTOR };
	m.desc[1] = (mach_msg_port_descriptor_t){ .name = gone, .disposition = MACH_MSG_TYPE_MOVE_SEND, .type = MACH_MSG_PORT_DESCRIPTOR };
	memset(m.data, 0x5a, data_size);
	static message_t before;
	before = m;
	expect_rc(send2(&m, size, vector), MACH_SEND_INVALID_RIGHT, "a descriptor naming no right is refused");
	expect(memcmp(&before, &m, size) == 0, "a send refused at copyin leaves the buffer untouched");
}

int main(void)
{
	self = mach_task_self();
	msg2_internal = (msg2_fn)dlsym(RTLD_DEFAULT, "mach_msg2_internal");
	expect(msg2_internal != NULL, "libsystem_kernel exports mach_msg2_internal");
	const mach_msg_size_t sizes[] = { offsetof(message_t, data) + 16, sizeof(message_t) };
	for (int vector = 0; vector < 2; vector++) {
		for (int i = 0; i < 2; i++) {
			run(vector, sizes[i]);
		}
	}
	printf("PASS: a mach_msg2 send that times out leaves the pseudo-received message in the caller's buffer\n");
	return 0;
}
