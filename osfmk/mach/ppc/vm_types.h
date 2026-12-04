/*
 * Copyright (C) 2026 Lubos Dolezel
 *
 * 32-bit PowerPC definitions of the machine-dependent Mach interface, written from the
 * documented user-visible contract (user space only; no kernel parts).
 */
#ifndef _MACH_PPC_VM_TYPES_H_
#define _MACH_PPC_VM_TYPES_H_

#ifndef ASSEMBLER

#include <ppc/_types.h>
#include <stdint.h>

typedef __darwin_natural_t      natural_t;
typedef int                     integer_t;

/* The 32-bit PowerPC ABI: user addresses and sizes are 32 bits wide. */
typedef natural_t               vm_offset_t;
typedef natural_t               vm_size_t;

/* The mach_vm_* interface is 64-bit whatever the address size of the task. */
typedef uint64_t                mach_vm_address_t;
typedef uint64_t                mach_vm_offset_t;
typedef uint64_t                mach_vm_size_t;

typedef uint64_t                vm_map_offset_t;
typedef uint64_t                vm_map_address_t;
typedef uint64_t                vm_map_size_t;

typedef mach_vm_address_t       mach_port_context_t;

#endif  /* ASSEMBLER */

#define MACH_MSG_TYPE_INTEGER_T MACH_MSG_TYPE_INTEGER_32

#endif  /* _MACH_PPC_VM_TYPES_H_ */
