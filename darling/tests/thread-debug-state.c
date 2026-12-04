// Copyright (C) 2026 Lubos Dolezel
//
// thread_set_state() / thread_get_state() with x86_DEBUG_STATE64 (x86_64 only).
//
// Observed on macOS 26.7.3 and 10.14.4: a thread starts with all debug registers zero; the registers stored by
// thread_set_state are read back, except that dr4 and dr5 read as 0 and dr7 has its reserved bit 10 set and its
// reserved bits 11, 12, 14 and 15 clear; dr7 with a global-enable bit (G0..G3), or with a breakpoint whose
// R/W field is 0 (execute) and whose LEN field is not 0, is KERN_INVALID_ARGUMENT; a count that is too small is
// KERN_INVALID_ARGUMENT. Arming a breakpoint (a local-enable bit) is not covered here.
#include <mach/mach.h>
#include <mach/thread_status.h>
#include <stdio.h>
#include <string.h>

static int failures;
#define CHECK(cond, ...) do { if (!(cond)) { failures++; printf("FAIL: " __VA_ARGS__); printf("\n"); } } while (0)

int main(void)
{
	setvbuf(stdout, NULL, _IOLBF, 0);
#ifdef __x86_64__
	x86_debug_state64_t ds;
	mach_msg_type_number_t cnt = x86_DEBUG_STATE64_COUNT;
	thread_act_t t = mach_thread_self();

	memset(&ds, 0xee, sizeof(ds));
	kern_return_t kr = thread_get_state(t, x86_DEBUG_STATE64, (thread_state_t)&ds, &cnt);
	CHECK(kr == KERN_SUCCESS && cnt == x86_DEBUG_STATE64_COUNT, "initial get: kr=%d count=%u", kr, cnt);
	CHECK(ds.__dr0 == 0 && ds.__dr1 == 0 && ds.__dr2 == 0 && ds.__dr3 == 0 && ds.__dr6 == 0 && ds.__dr7 == 0, "initial state is not zero (dr0 %llx dr7 %llx)", ds.__dr0, ds.__dr7);

	memset(&ds, 0, sizeof(ds));
	ds.__dr0 = 0x1234000; ds.__dr1 = 0x5678000; ds.__dr2 = 0x9000; ds.__dr3 = 0xa000; ds.__dr4 = 0x77; ds.__dr5 = 0x88;
	kr = thread_set_state(t, x86_DEBUG_STATE64, (thread_state_t)&ds, x86_DEBUG_STATE64_COUNT);
	CHECK(kr == KERN_SUCCESS, "set disabled state: kr=%d", kr);
	memset(&ds, 0xee, sizeof(ds));
	cnt = x86_DEBUG_STATE64_COUNT;
	kr = thread_get_state(t, x86_DEBUG_STATE64, (thread_state_t)&ds, &cnt);
	CHECK(kr == KERN_SUCCESS, "get after set: kr=%d", kr);
	CHECK(ds.__dr0 == 0x1234000 && ds.__dr1 == 0x5678000 && ds.__dr2 == 0x9000 && ds.__dr3 == 0xa000, "dr0..dr3 read back %llx %llx %llx %llx", ds.__dr0, ds.__dr1, ds.__dr2, ds.__dr3);
	CHECK(ds.__dr4 == 0 && ds.__dr5 == 0, "dr4/dr5 read back %llx/%llx, want 0", ds.__dr4, ds.__dr5);
	CHECK(ds.__dr7 == 0x400, "dr7 reads back %llx, want 0x400", ds.__dr7);

	memset(&ds, 0, sizeof(ds));
	ds.__dr7 = 0xaa;
	kr = thread_set_state(t, x86_DEBUG_STATE64, (thread_state_t)&ds, x86_DEBUG_STATE64_COUNT);
	CHECK(kr == KERN_INVALID_ARGUMENT, "global-enable bits: kr=%d, want %d", kr, KERN_INVALID_ARGUMENT);
	ds.__dr7 = 3ULL << 18;
	kr = thread_set_state(t, x86_DEBUG_STATE64, (thread_state_t)&ds, x86_DEBUG_STATE64_COUNT);
	CHECK(kr == KERN_INVALID_ARGUMENT, "execute breakpoint with a length: kr=%d, want %d", kr, KERN_INVALID_ARGUMENT);
	kr = thread_set_state(t, x86_DEBUG_STATE64, (thread_state_t)&ds, 3);
	CHECK(kr == KERN_INVALID_ARGUMENT, "short count: kr=%d, want %d", kr, KERN_INVALID_ARGUMENT);

	memset(&ds, 0, sizeof(ds));
	ds.__dr7 = 0xffff0000ULL | (1ULL << 10) | (1ULL << 11) | (1ULL << 14);
	kr = thread_set_state(t, x86_DEBUG_STATE64, (thread_state_t)&ds, x86_DEBUG_STATE64_COUNT);
	CHECK(kr == KERN_SUCCESS, "dr7 with reserved bits: kr=%d", kr);
	memset(&ds, 0, sizeof(ds));
	cnt = x86_DEBUG_STATE64_COUNT;
	thread_get_state(t, x86_DEBUG_STATE64, (thread_state_t)&ds, &cnt);
	CHECK(ds.__dr7 == 0xffff0400ULL, "dr7 with reserved bits reads back %llx, want 0xffff0400", ds.__dr7);

	// put the state back to zero
	memset(&ds, 0, sizeof(ds));
	thread_set_state(t, x86_DEBUG_STATE64, (thread_state_t)&ds, x86_DEBUG_STATE64_COUNT);
#else
	printf("note: x86_DEBUG_STATE64 is x86_64 only\n");
#endif
	printf(failures ? "FAILED\n" : "PASS\n");
	return failures ? 1 : 0;
}
