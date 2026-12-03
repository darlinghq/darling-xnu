// An out-of-line descriptor with `deallocate` set (MIG's [dealloc] data, <mach/message.h>) removes the whole pages of
// the range from the sender's address space once the message has been copied in, whatever happens to the send
// afterwards (a send that times out has consumed it); a descriptor without it, and a message that fails before its
// body is copied in, leave the memory alone. The receiver gets the bytes either way.
#include <mach/mach.h>
#include <mach/message.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <errno.h>

static vm_size_t PG;
typedef struct { mach_msg_header_t h; mach_msg_body_t b; mach_msg_ool_descriptor_t d[2]; } send_t;
typedef struct { send_t m; mach_msg_trailer_t t; } recv_t;

static int failures;
#define CHECK(c, ...) do { if (!(c)) { failures++; fprintf(stderr, "FAIL line %d: %s  ", __LINE__, #c); fprintf(stderr, __VA_ARGS__); fprintf(stderr, "\n"); } } while (0)

static int mapped(void* a) {
	vm_address_t addr = (vm_address_t)((uintptr_t)a & ~(PG - 1)); vm_size_t size = 0; vm_region_basic_info_data_64_t info; mach_msg_type_number_t cnt = VM_REGION_BASIC_INFO_COUNT_64; mach_port_t obj;
	kern_return_t k = vm_region_64(mach_task_self(), &addr, &size, VM_REGION_BASIC_INFO_64, (vm_region_info_t)&info, &cnt, &obj);
	return k == KERN_SUCCESS && addr <= (vm_address_t)((uintptr_t)a & ~(PG - 1));
}

static mach_port_t newport(void) {
	mach_port_t p;
	mach_port_allocate(mach_task_self(), MACH_PORT_RIGHT_RECEIVE, &p);
	mach_port_insert_right(mach_task_self(), p, p, MACH_MSG_TYPE_MAKE_SEND);
	return p;
}

static void fill(char* a, size_t n, int seed) { for (size_t i = 0; i < n; i++) a[i] = (char)(i * 7 + seed); }
static int same(const char* a, size_t n, int seed) { for (size_t i = 0; i < n; i++) if (a[i] != (char)(i * 7 + seed)) return 0; return 1; }

static kern_return_t send_ool(mach_port_t port, void* a0, size_t n0, int dealloc0, void* a1, size_t n1, int dealloc1, mach_msg_option_t opt, mach_msg_timeout_t to) {
	send_t m; memset(&m, 0, sizeof m);
	int nd = a1 ? 2 : 1;
	m.h.msgh_bits = MACH_MSGH_BITS(MACH_MSG_TYPE_COPY_SEND, 0) | MACH_MSGH_BITS_COMPLEX;
	m.h.msgh_size = sizeof(mach_msg_header_t) + sizeof(mach_msg_body_t) + nd * sizeof(mach_msg_ool_descriptor_t);
	m.h.msgh_remote_port = port; m.h.msgh_id = 77;
	m.b.msgh_descriptor_count = nd;
	m.d[0].address = a0; m.d[0].size = n0; m.d[0].deallocate = dealloc0; m.d[0].copy = MACH_MSG_VIRTUAL_COPY; m.d[0].type = MACH_MSG_OOL_DESCRIPTOR;
	if (a1) { m.d[1].address = a1; m.d[1].size = n1; m.d[1].deallocate = dealloc1; m.d[1].copy = MACH_MSG_VIRTUAL_COPY; m.d[1].type = MACH_MSG_OOL_DESCRIPTOR; }
	return mach_msg(&m.h, MACH_SEND_MSG | opt, m.h.msgh_size, 0, MACH_PORT_NULL, to, MACH_PORT_NULL);
}

static kern_return_t recv_ool(mach_port_t port, recv_t* r) {
	memset(r, 0, sizeof *r);
	return mach_msg(&r->m.h, MACH_RCV_MSG | MACH_RCV_TIMEOUT, 0, sizeof *r, port, 2000, MACH_PORT_NULL);
}

int main(void) {
	PG = vm_page_size;
	mach_port_t port = newport();
	recv_t r; kern_return_t kr;
	vm_address_t a = 0, b = 0;

	// 1. aligned, three pages, deallocate
	vm_allocate(mach_task_self(), &a, 3 * PG, VM_FLAGS_ANYWHERE);
	fill((char*)a, 3 * PG, 1);
	kr = send_ool(port, (void*)a, 3 * PG, 1, NULL, 0, 0, 0, 0);
	CHECK(kr == KERN_SUCCESS, "send aligned dealloc kr=0x%x", kr);
	CHECK(!mapped((void*)a) && !mapped((char*)a + PG) && !mapped((char*)a + 2 * PG), "source pages gone after send");
	kr = recv_ool(port, &r);
	CHECK(kr == KERN_SUCCESS && r.m.d[0].size == 3 * PG && same(r.m.d[0].address, 3 * PG, 1), "received data intact kr=0x%x", kr);
	vm_deallocate(mach_task_self(), (vm_address_t)r.m.d[0].address, r.m.d[0].size);

	// 2. deallocate = FALSE keeps the source
	a = 0; vm_allocate(mach_task_self(), &a, 2 * PG, VM_FLAGS_ANYWHERE);
	fill((char*)a, 2 * PG, 2);
	kr = send_ool(port, (void*)a, 2 * PG, 0, NULL, 0, 0, 0, 0);
	CHECK(kr == KERN_SUCCESS && mapped((void*)a) && same((char*)a, 2 * PG, 2), "dealloc FALSE keeps source mapped");
	recv_ool(port, &r); vm_deallocate(mach_task_self(), (vm_address_t)r.m.d[0].address, r.m.d[0].size);
	vm_deallocate(mach_task_self(), a, 2 * PG);

	// 3. unaligned buffer crossing a page boundary: the whole pages of the range leave
	a = 0; vm_allocate(mach_task_self(), &a, 4 * PG, VM_FLAGS_ANYWHERE);
	fill((char*)a + 100, PG + 500, 3);
	kr = send_ool(port, (char*)a + 100, PG + 500, 1, NULL, 0, 0, 0, 0);
	CHECK(kr == KERN_SUCCESS && !mapped((void*)a) && !mapped((char*)a + PG) && mapped((char*)a + 2 * PG) && mapped((char*)a + 3 * PG), "unaligned range: pages 0-1 gone, 2-3 kept (kr=0x%x)", kr);
	kr = recv_ool(port, &r);
	CHECK(kr == KERN_SUCCESS && r.m.d[0].size == PG + 500 && same(r.m.d[0].address, PG + 500, 3), "unaligned data intact");
	vm_deallocate(mach_task_self(), (vm_address_t)r.m.d[0].address, r.m.d[0].size);
	vm_deallocate(mach_task_self(), a + 2 * PG, 2 * PG);

	// 4. two descriptors, one deallocated and one kept
	a = 0; b = 0;
	vm_allocate(mach_task_self(), &a, PG, VM_FLAGS_ANYWHERE); vm_allocate(mach_task_self(), &b, 2 * PG, VM_FLAGS_ANYWHERE);
	fill((char*)a, PG, 4); fill((char*)b, 2 * PG, 5);
	kr = send_ool(port, (void*)a, PG, 1, (void*)b, 2 * PG, 0, 0, 0);
	CHECK(kr == KERN_SUCCESS && !mapped((void*)a) && mapped((void*)b), "two descriptors: first gone, second kept");
	kr = recv_ool(port, &r);
	CHECK(kr == KERN_SUCCESS && same(r.m.d[0].address, PG, 4) && same(r.m.d[1].address, 2 * PG, 5), "two descriptors intact");
	vm_deallocate(mach_task_self(), (vm_address_t)r.m.d[0].address, r.m.d[0].size);
	vm_deallocate(mach_task_self(), (vm_address_t)r.m.d[1].address, r.m.d[1].size);
	vm_deallocate(mach_task_self(), b, 2 * PG);

	// 5. invalid destination: the header copyin fails first, the memory stays
	a = 0; vm_allocate(mach_task_self(), &a, PG, VM_FLAGS_ANYWHERE); fill((char*)a, PG, 6);
	kr = send_ool((mach_port_t)0x7777, (void*)a, PG, 1, NULL, 0, 0, 0, 0);
	CHECK(kr == MACH_SEND_INVALID_DEST && mapped((void*)a), "invalid dest: kr=0x%x, source mapped=%d", kr, mapped((void*)a));
	vm_deallocate(mach_task_self(), a, PG);

	// 6. full queue, send with a timeout: the message copyin succeeded before the queue was found full
	{
		mach_port_t q = newport();
		mach_port_limits_t lim = { 1 };
		mach_port_set_attributes(mach_task_self(), q, MACH_PORT_LIMITS_INFO, (mach_port_info_t)&lim, MACH_PORT_LIMITS_INFO_COUNT);
		vm_address_t a1 = 0, a2 = 0;
		vm_allocate(mach_task_self(), &a1, PG, VM_FLAGS_ANYWHERE); vm_allocate(mach_task_self(), &a2, PG, VM_FLAGS_ANYWHERE);
		fill((char*)a1, PG, 8); fill((char*)a2, PG, 9);
		kr = send_ool(q, (void*)a1, PG, 1, NULL, 0, 0, MACH_SEND_TIMEOUT, 100);
		CHECK(kr == KERN_SUCCESS, "first send to limit-1 queue kr=0x%x", kr);
		kr = send_ool(q, (void*)a2, PG, 1, NULL, 0, 0, MACH_SEND_TIMEOUT, 100);
				CHECK(kr == MACH_SEND_TIMED_OUT && !mapped((void*)a2), "timed-out send: source consumed as on macOS (kr=0x%x mapped=%d)", kr, mapped((void*)a2));
	}

	// 7. send+receive in one mach_msg call to ourselves (the receive blocks in the same call)
	{
		a = 0; vm_allocate(mach_task_self(), &a, PG, VM_FLAGS_ANYWHERE); fill((char*)a, PG, 11);
		recv_t both; send_t m; memset(&m, 0, sizeof m); memset(&both, 0, sizeof both);
		m.h.msgh_bits = MACH_MSGH_BITS(MACH_MSG_TYPE_COPY_SEND, MACH_MSG_TYPE_COPY_SEND) | MACH_MSGH_BITS_COMPLEX;
		m.h.msgh_size = sizeof(mach_msg_header_t) + sizeof(mach_msg_body_t) + sizeof(mach_msg_ool_descriptor_t);
		m.h.msgh_remote_port = port; m.h.msgh_local_port = port; m.b.msgh_descriptor_count = 1;
		m.d[0].address = (void*)a; m.d[0].size = PG; m.d[0].deallocate = 1; m.d[0].copy = MACH_MSG_VIRTUAL_COPY; m.d[0].type = MACH_MSG_OOL_DESCRIPTOR;
		memcpy(&both.m, &m, sizeof m);
		kr = mach_msg(&both.m.h, MACH_SEND_MSG | MACH_RCV_MSG, m.h.msgh_size, sizeof both, port, 0, MACH_PORT_NULL);
		CHECK(kr == KERN_SUCCESS && same(both.m.d[0].address, PG, 11), "combined send+receive kr=0x%x (high bits must be clean)", kr);
	}
	if (!failures) puts("ok");
	return failures != 0;
}
