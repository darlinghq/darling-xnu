// Regression test for 32-bit big-endian (PPC) Mach complex descriptor byte-order conversion.
// Exercises port, OOL, OOL volatile, and OOL ports descriptors across boundary sizes/counts
// including % 256 in {1, 2, 3, 4} that previously triggered SECOND_WORD_TYPE_BYTE misclassification.
#include <mach/mach.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures;

static void check(int ok, const char *name) {
	if (ok) {
		printf("PASS %s\n", name);
	} else {
		fprintf(stderr, "FAIL %s\n", name);
		failures++;
	}
}

static mach_port_t alloc_port(void) {
	mach_port_t p = MACH_PORT_NULL;
	kern_return_t kr = mach_port_allocate(mach_task_self(), MACH_PORT_RIGHT_RECEIVE, &p);
	if (kr != KERN_SUCCESS) {
		fprintf(stderr, "mach_port_allocate failed: %s\n", mach_error_string(kr));
		exit(2);
	}
	kr = mach_port_insert_right(mach_task_self(), p, p, MACH_MSG_TYPE_MAKE_SEND);
	if (kr != KERN_SUCCESS) {
		fprintf(stderr, "mach_port_insert_right failed: %s\n", mach_error_string(kr));
		exit(2);
	}
	return p;
}

static void free_port(mach_port_t p) {
	if (p != MACH_PORT_NULL)
		mach_port_destroy(mach_task_self(), p);
}

static void test_port_descriptors(mach_port_t q) {
	static const mach_msg_size_t pads[] = { 0, 1, 2, 3, 4, 257 };
	mach_port_t target = alloc_port();

	for (size_t i = 0; i < sizeof(pads) / sizeof(pads[0]); i++) {
		struct {
			mach_msg_header_t h;
			mach_msg_body_t b;
			mach_msg_port_descriptor_t d;
		} s;
		struct {
			mach_msg_header_t h;
			mach_msg_body_t b;
			mach_msg_port_descriptor_t d;
			mach_msg_trailer_t t;
		} r;
		char label[64];
		snprintf(label, sizeof(label), "port pad1=%u", (unsigned)pads[i]);

		memset(&s, 0, sizeof(s));
		memset(&r, 0, sizeof(r));
		s.h.msgh_bits = MACH_MSGH_BITS(MACH_MSG_TYPE_COPY_SEND, 0) | MACH_MSGH_BITS_COMPLEX;
		s.h.msgh_size = sizeof(s);
		s.h.msgh_remote_port = q;
		s.h.msgh_id = 100 + (mach_msg_id_t)i;
		s.b.msgh_descriptor_count = 1;
		s.d.name = target;
		s.d.pad1 = pads[i];
		s.d.disposition = MACH_MSG_TYPE_COPY_SEND;
		s.d.type = MACH_MSG_PORT_DESCRIPTOR;

		mach_msg_return_t kr = mach_msg(&s.h, MACH_SEND_MSG | MACH_SEND_TIMEOUT, sizeof(s), 0, MACH_PORT_NULL, 1000, MACH_PORT_NULL);
		if (kr != MACH_MSG_SUCCESS) {
			fprintf(stderr, "  send %s: %s\n", label, mach_error_string(kr));
			check(0, label);
			continue;
		}
		int send_ok = (s.d.name == target && s.d.pad1 == pads[i] && s.d.type == MACH_MSG_PORT_DESCRIPTOR);
		kr = mach_msg(&r.h, MACH_RCV_MSG | MACH_RCV_TIMEOUT, 0, sizeof(r), q, 1000, MACH_PORT_NULL);
		if (kr != MACH_MSG_SUCCESS) {
			fprintf(stderr, "  recv %s: %s\n", label, mach_error_string(kr));
			check(0, label);
			continue;
		}
		int recv_ok = (r.b.msgh_descriptor_count == 1 && r.d.type == MACH_MSG_PORT_DESCRIPTOR && r.d.name == target);
		if (r.d.name != MACH_PORT_NULL)
			mach_port_deallocate(mach_task_self(), r.d.name);
		check(send_ok && recv_ok, label);
	}
	free_port(target);
}

static void test_ool_descriptors(mach_port_t q, mach_msg_descriptor_type_t dtype, const char *prefix,
                                 const mach_msg_size_t *sizes, size_t nsizes) {
	enum { GUARD = 64, MAX_SIZE = 512 };
	uint8_t buf[GUARD + MAX_SIZE + GUARD];
	uint8_t expect_buf[MAX_SIZE];

	for (size_t i = 0; i < nsizes; i++) {
		mach_msg_size_t sz = sizes[i];
		struct {
			mach_msg_header_t h;
			mach_msg_body_t b;
			mach_msg_ool_descriptor_t d;
		} s;
		struct {
			mach_msg_header_t h;
			mach_msg_body_t b;
			mach_msg_ool_descriptor_t d;
			mach_msg_trailer_t t;
		} r;
		char label[64];
		snprintf(label, sizeof(label), "%s size=%u", prefix, (unsigned)sz);

		memset(buf, 0xA5, sizeof(buf));
		for (mach_msg_size_t j = 0; j < sz; j++) {
			uint8_t v = (uint8_t)((j * 37u + i * 13u + 1u) & 0xFFu);
			buf[GUARD + j] = v;
			expect_buf[j] = v;
		}

		memset(&s, 0, sizeof(s));
		memset(&r, 0, sizeof(r));
		s.h.msgh_bits = MACH_MSGH_BITS(MACH_MSG_TYPE_COPY_SEND, 0) | MACH_MSGH_BITS_COMPLEX;
		s.h.msgh_size = sizeof(s);
		s.h.msgh_remote_port = q;
		s.h.msgh_id = 200 + (mach_msg_id_t)i;
		s.b.msgh_descriptor_count = 1;
		s.d.address = buf + GUARD;
		s.d.size = sz;
		s.d.deallocate = 0;
		s.d.copy = MACH_MSG_VIRTUAL_COPY;
		s.d.type = dtype;

		mach_msg_return_t kr = mach_msg(&s.h, MACH_SEND_MSG | MACH_SEND_TIMEOUT, sizeof(s), 0, MACH_PORT_NULL, 1000, MACH_PORT_NULL);
		if (kr != MACH_MSG_SUCCESS) {
			fprintf(stderr, "  send %s: %s\n", label, mach_error_string(kr));
			check(0, label);
			continue;
		}
		int guard_ok = 1;
		for (size_t j = 0; j < GUARD; j++) {
			if (buf[j] != 0xA5 || buf[GUARD + MAX_SIZE + j] != 0xA5)
				guard_ok = 0;
		}
		int payload_send_ok = (sz == 0 || memcmp(buf + GUARD, expect_buf, sz) == 0);
		int desc_send_ok = (s.d.address == buf + GUARD && s.d.size == sz && s.d.type == dtype && s.d.deallocate == 0);

		kr = mach_msg(&r.h, MACH_RCV_MSG | MACH_RCV_TIMEOUT, 0, sizeof(r), q, 1000, MACH_PORT_NULL);
		if (kr != MACH_MSG_SUCCESS) {
			fprintf(stderr, "  recv %s: %s\n", label, mach_error_string(kr));
			check(0, label);
			continue;
		}
		int recv_ok = (r.b.msgh_descriptor_count == 1 && r.d.type == dtype && r.d.size == sz);
		if (recv_ok && sz > 0)
			recv_ok = (r.d.address != NULL && memcmp(r.d.address, expect_buf, sz) == 0);
		if (r.d.address != NULL && r.d.size > 0)
			vm_deallocate(mach_task_self(), (vm_address_t)r.d.address, r.d.size);
		check(guard_ok && payload_send_ok && desc_send_ok && recv_ok, label);
	}
}

static void test_ool_ports(mach_port_t q) {
	static const mach_msg_size_t counts[] = { 0, 1, 2, 3, 4, 5 };
	mach_port_t targets[5];
	for (size_t i = 0; i < 5; i++)
		targets[i] = alloc_port();

	for (size_t i = 0; i < sizeof(counts) / sizeof(counts[0]); i++) {
		mach_msg_size_t cnt = counts[i];
		mach_port_t arr[5];
		for (mach_msg_size_t j = 0; j < cnt; j++)
			arr[j] = targets[j];
		struct {
			mach_msg_header_t h;
			mach_msg_body_t b;
			mach_msg_ool_ports_descriptor_t d;
		} s;
		struct {
			mach_msg_header_t h;
			mach_msg_body_t b;
			mach_msg_ool_ports_descriptor_t d;
			mach_msg_trailer_t t;
		} r;
		char label[64];
		snprintf(label, sizeof(label), "ool_ports count=%u", (unsigned)cnt);

		memset(&s, 0, sizeof(s));
		memset(&r, 0, sizeof(r));
		s.h.msgh_bits = MACH_MSGH_BITS(MACH_MSG_TYPE_COPY_SEND, 0) | MACH_MSGH_BITS_COMPLEX;
		s.h.msgh_size = sizeof(s);
		s.h.msgh_remote_port = q;
		s.h.msgh_id = 300 + (mach_msg_id_t)i;
		s.b.msgh_descriptor_count = 1;
		s.d.address = cnt ? arr : NULL;
		s.d.count = cnt;
		s.d.deallocate = 0;
		s.d.copy = MACH_MSG_VIRTUAL_COPY;
		s.d.disposition = MACH_MSG_TYPE_COPY_SEND;
		s.d.type = MACH_MSG_OOL_PORTS_DESCRIPTOR;

		mach_msg_return_t kr = mach_msg(&s.h, MACH_SEND_MSG | MACH_SEND_TIMEOUT, sizeof(s), 0, MACH_PORT_NULL, 1000, MACH_PORT_NULL);
		if (kr != MACH_MSG_SUCCESS) {
			fprintf(stderr, "  send %s: %s\n", label, mach_error_string(kr));
			check(0, label);
			continue;
		}
		int send_ok = (s.d.count == cnt && s.d.type == MACH_MSG_OOL_PORTS_DESCRIPTOR && s.d.address == (cnt ? arr : NULL));
		for (mach_msg_size_t j = 0; j < cnt; j++) {
			if (arr[j] != targets[j])
				send_ok = 0;
		}

		kr = mach_msg(&r.h, MACH_RCV_MSG | MACH_RCV_TIMEOUT, 0, sizeof(r), q, 1000, MACH_PORT_NULL);
		if (kr != MACH_MSG_SUCCESS) {
			fprintf(stderr, "  recv %s: %s\n", label, mach_error_string(kr));
			check(0, label);
			continue;
		}
		int recv_ok = (r.b.msgh_descriptor_count == 1 && r.d.type == MACH_MSG_OOL_PORTS_DESCRIPTOR && r.d.count == cnt);
		if (recv_ok && cnt > 0) {
			mach_port_t *rports = (mach_port_t *)r.d.address;
			if (rports == NULL) {
				recv_ok = 0;
			} else {
				for (mach_msg_size_t j = 0; j < cnt; j++) {
					if (rports[j] != targets[j])
						recv_ok = 0;
					if (rports[j] != MACH_PORT_NULL)
						mach_port_deallocate(mach_task_self(), rports[j]);
				}
			}
		}
		if (r.d.address != NULL && r.d.count > 0)
			vm_deallocate(mach_task_self(), (vm_address_t)r.d.address, r.d.count * sizeof(mach_port_t));
		check(send_ok && recv_ok, label);
	}

	/* Deallocate=1: sender must not touch the unmapped port array during unsend. */
	vm_address_t vaddr = 0;
	kern_return_t vkr = vm_allocate(mach_task_self(), &vaddr, vm_page_size, VM_FLAGS_ANYWHERE);
	if (vkr != KERN_SUCCESS) {
		fprintf(stderr, "  vm_allocate failed: %s\n", mach_error_string(vkr));
		check(0, "ool_ports count=2 deallocate=1");
	} else {
		mach_port_t *vports = (mach_port_t *)vaddr;
		vports[0] = targets[0];
		vports[1] = targets[1];
		struct {
			mach_msg_header_t h;
			mach_msg_body_t b;
			mach_msg_ool_ports_descriptor_t d;
		} s;
		struct {
			mach_msg_header_t h;
			mach_msg_body_t b;
			mach_msg_ool_ports_descriptor_t d;
			mach_msg_trailer_t t;
		} r;
		memset(&s, 0, sizeof(s));
		memset(&r, 0, sizeof(r));
		s.h.msgh_bits = MACH_MSGH_BITS(MACH_MSG_TYPE_COPY_SEND, 0) | MACH_MSGH_BITS_COMPLEX;
		s.h.msgh_size = sizeof(s);
		s.h.msgh_remote_port = q;
		s.h.msgh_id = 350;
		s.b.msgh_descriptor_count = 1;
		s.d.address = vports;
		s.d.count = 2;
		s.d.deallocate = 1;
		s.d.copy = MACH_MSG_VIRTUAL_COPY;
		s.d.disposition = MACH_MSG_TYPE_COPY_SEND;
		s.d.type = MACH_MSG_OOL_PORTS_DESCRIPTOR;

		mach_msg_return_t kr = mach_msg(&s.h, MACH_SEND_MSG | MACH_SEND_TIMEOUT, sizeof(s), 0, MACH_PORT_NULL, 1000, MACH_PORT_NULL);
		int ok = (kr == MACH_MSG_SUCCESS && s.d.address == vports && s.d.count == 2 &&
		          s.d.type == MACH_MSG_OOL_PORTS_DESCRIPTOR && s.d.deallocate == 1);
		if (kr == MACH_MSG_SUCCESS) {
			kr = mach_msg(&r.h, MACH_RCV_MSG | MACH_RCV_TIMEOUT, 0, sizeof(r), q, 1000, MACH_PORT_NULL);
			ok = ok && (kr == MACH_MSG_SUCCESS && r.b.msgh_descriptor_count == 1 &&
			            r.d.type == MACH_MSG_OOL_PORTS_DESCRIPTOR && r.d.count == 2 && r.d.address != NULL);
			if (ok) {
				mach_port_t *rports = (mach_port_t *)r.d.address;
				ok = (rports[0] == targets[0] && rports[1] == targets[1]);
				mach_port_deallocate(mach_task_self(), rports[0]);
				mach_port_deallocate(mach_task_self(), rports[1]);
			}
			if (r.d.address != NULL && r.d.count > 0)
				vm_deallocate(mach_task_self(), (vm_address_t)r.d.address, r.d.count * sizeof(mach_port_t));
		} else {
			vm_deallocate(mach_task_self(), vaddr, vm_page_size);
		}
		check(ok, "ool_ports count=2 deallocate=1");
	}

	for (size_t i = 0; i < 5; i++)
		free_port(targets[i]);
}

int main(void) {
	static const mach_msg_size_t ool_sizes[] = { 0, 1, 2, 3, 4, 5, 256, 257, 258, 259, 260, 512 };
	static const mach_msg_size_t vol_sizes[] = { 2, 257 };
	setvbuf(stdout, NULL, _IOLBF, 0);
	mach_port_t q = alloc_port();

	test_port_descriptors(q);
	test_ool_descriptors(q, MACH_MSG_OOL_DESCRIPTOR, "ool", ool_sizes, sizeof(ool_sizes) / sizeof(ool_sizes[0]));
	test_ool_descriptors(q, MACH_MSG_OOL_VOLATILE_DESCRIPTOR, "ool_volatile", vol_sizes, sizeof(vol_sizes) / sizeof(vol_sizes[0]));
	test_ool_ports(q);

	free_port(q);
	printf("%s\n", failures ? "FAILED" : "ALL PASSED");
	return failures != 0;
}
