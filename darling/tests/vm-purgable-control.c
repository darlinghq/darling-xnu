/*
 * Copyright (C) 2026 Lubos Dolezel
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// mach_vm_purgable_control() on purgeable memory of the own task. The system may purge volatile memory, but it has to
// say so: unless the old state is VM_PURGABLE_EMPTY, the contents are still there. Also passes on macOS.
// Build: clang -o vm-purgable-control vm-purgable-control.c

#include <mach/mach.h>
#include <mach/mach_vm.h>
#include <stdio.h>
#include <string.h>

#define SIZE (1024 * 1024)

static int failures;

#define CHECK(condition) do { \
	if (!(condition)) { \
		printf("line %d: %s\n", __LINE__, #condition); \
		failures++; \
	} \
} while (0)

int main(void)
{
	mach_vm_address_t address = 0;
	int state = -1;

	CHECK(mach_vm_allocate(mach_task_self(), &address, SIZE, VM_FLAGS_ANYWHERE | VM_FLAGS_PURGABLE) == KERN_SUCCESS);
	memset((void*)address, 5, SIZE);

	CHECK(mach_vm_purgable_control(mach_task_self(), address, VM_PURGABLE_GET_STATE, &state) == KERN_SUCCESS);
	CHECK((state & VM_PURGABLE_STATE_MASK) == VM_PURGABLE_NONVOLATILE);

	// SET_STATE returns the old state
	state = VM_PURGABLE_VOLATILE;
	CHECK(mach_vm_purgable_control(mach_task_self(), address, VM_PURGABLE_SET_STATE, &state) == KERN_SUCCESS);
	CHECK((state & VM_PURGABLE_STATE_MASK) == VM_PURGABLE_NONVOLATILE);
	state = VM_PURGABLE_NONVOLATILE;
	CHECK(mach_vm_purgable_control(mach_task_self(), address, VM_PURGABLE_SET_STATE, &state) == KERN_SUCCESS);
	if ((state & VM_PURGABLE_STATE_MASK) != VM_PURGABLE_EMPTY)
		CHECK(((char*)address)[0] == 5 && ((char*)address)[SIZE - 1] == 5);

	// the older call for the same thing
	CHECK(vm_purgable_control(mach_task_self(), (vm_address_t)address, VM_PURGABLE_GET_STATE, &state) == KERN_SUCCESS);
	CHECK((state & VM_PURGABLE_STATE_MASK) == VM_PURGABLE_NONVOLATILE);

	CHECK(mach_vm_purgable_control(mach_task_self(), address, 100, &state) == KERN_INVALID_ARGUMENT);
	CHECK(mach_vm_deallocate(mach_task_self(), address, SIZE) == KERN_SUCCESS);

	puts(failures ? "FAIL" : "PASS");
	return failures != 0;
}
