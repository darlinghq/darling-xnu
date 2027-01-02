// Copyright (C) 2026 Lubos Dolezel
#ifndef DARLING_EMULATION_PPC_DISPATCH_H
#define DARLING_EMULATION_PPC_DISPATCH_H

// The ppc entries of the system call dispatchers (bsd_syscall.S, mach_syscall.S, machdep_syscall.S).
//
// A stub enters with the call number in r0 and the arguments where the C calling convention puts them: r3-r10, then
// the parameter area of its caller's frame. The handler of the number is a C function with the same arguments, so it is
// called with r3-r10 as they are and with the next words of the parameter area copied into a frame of the dispatcher.
// Its result comes back in r3 (and r4).
//
// The BSD stubs keep their caller's return address in r11 across the call (SYS.h), which a C function may clobber, so
// the dispatcher saves r11. It saves its own return address in the link register slot of the frame it was called
// from, which the stubs, having no frame, leave unused.
//
// PPC_DISPATCH(table, size, unknown) uses r0, r11 and r12 only before the call.
//
// xtrace hooks (the BSD and Mach dispatchers): PPC_DISPATCH_HOOKED also reserves four nops at two places, which
// libxtrace overwrites with a call to its trampolines (lis r12; ori r12; mtctr r12; bctrl). The entry hook runs once the
// dispatcher has its frame and the stack arguments are copied: r3-r10 and r0 still hold the call, and the trampoline
// stores r3-r10 in the dispatcher's parameter area, next to the copied words. The exit hook runs before the epilogue,
// with the result in r3 (and r4). At both places r12, ctr and lr are free: the dispatcher has saved its return address.

#define PPC_DISPATCH_FRAME 128
#define PPC_DISPATCH_R11 112
// The parameter area starts at 24; the first eight words stand for r3-r10, and the words after them are on the stack
#define PPC_DISPATCH_STACK_ARGS 56

#define PPC_DISPATCH_COPY(n) \
	lwz r12, (PPC_DISPATCH_FRAME + PPC_DISPATCH_STACK_ARGS + 4 * (n))(r1) @\
	stw r12, (PPC_DISPATCH_STACK_ARGS + 4 * (n))(r1)

#define PPC_DISPATCH_HOOK(label) label: @ nop @ nop @ nop @ nop

#define PPC_DISPATCH(table, size, unknown) PPC_DISPATCH_HOOKED(table, size, unknown, , )

#define PPC_DISPATCH_HOOKED(table, size, unknown, entry_hook, exit_hook) \
	mflr r12 @\
	stw r12, 8(r1) @\
	stwu r1, -PPC_DISPATCH_FRAME(r1) @\
	stw r11, PPC_DISPATCH_R11(r1) @\
	PPC_DISPATCH_COPY(0) @\
	PPC_DISPATCH_COPY(1) @\
	PPC_DISPATCH_COPY(2) @\
	PPC_DISPATCH_COPY(3) @\
	PPC_DISPATCH_COPY(4) @\
	PPC_DISPATCH_COPY(5) @\
	entry_hook @\
	cmplwi r0, size @\
	bge- 2f @\
	bcl 20, 31, 1f @\
1:	mflr r12 @\
	addis r12, r12, ha16(L##table##$non_lazy_ptr - 1b) @\
	lwz r12, lo16(L##table##$non_lazy_ptr - 1b)(r12) @\
	slwi r11, r0, 2 @\
	lwzx r12, r12, r11 @\
	cmpwi r12, 0 @\
	beq- 2f @\
	mtctr r12 @\
	bctrl @\
	b 3f @\
2:	mr r3, r0 @\
	bl unknown @\
3:	exit_hook @\
	lwz r11, PPC_DISPATCH_R11(r1) @\
	lwz r1, 0(r1) @\
	lwz r12, 8(r1) @\
	mtlr r12 @\
	blr

#define PPC_DISPATCH_TABLE_POINTER(table) \
	.non_lazy_symbol_pointer @\
L##table##$non_lazy_ptr: @\
	.indirect_symbol table @\
	.long 0 @\
	.text

#endif // DARLING_EMULATION_PPC_DISPATCH_H
