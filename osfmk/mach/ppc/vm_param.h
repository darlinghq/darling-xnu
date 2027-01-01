/*
 * Copyright (C) 2026 Lubos Dolezel
 *
 * 32-bit PowerPC definitions of the machine-dependent Mach interface, written from the
 * documented user-visible contract (user space only; no kernel parts).
 */
#ifndef _MACH_PPC_VM_PARAM_H_
#define _MACH_PPC_VM_PARAM_H_

#if !defined(KERNEL) && !defined(__ASSEMBLER__)
#include <mach/vm_page_size.h>
#endif

#define BYTE_SIZE               8               /* byte size in bits */

#define PPC_PGBYTES             4096            /* bytes per page */
#define PPC_PGSHIFT             12              /* bitshift for pages */

#define PAGE_SHIFT              PPC_PGSHIFT
#define PAGE_SIZE               PPC_PGBYTES
#define PAGE_MASK               (PAGE_SIZE - 1)

#define PAGE_MAX_SHIFT          14              /* hosts may run 16K pages */
#define PAGE_MAX_SIZE           (1 << PAGE_MAX_SHIFT)
#define PAGE_MAX_MASK           (PAGE_MAX_SIZE - 1)

#define PAGE_MIN_SHIFT          PAGE_SHIFT
#define PAGE_MIN_SIZE           PAGE_SIZE
#define PAGE_MIN_MASK           PAGE_MASK

#define VM_MIN_ADDRESS64        ((user_addr_t) 0x0000000000000000ULL)
#define VM_MAX_PAGE_ADDRESS     ((user_addr_t) 0x00000000FFFFF000ULL)
#define VM_USRSTACK64           ((user_addr_t) 0x00000000C0000000ULL)

#define MACH_VM_MIN_ADDRESS     ((mach_vm_offset_t) 0)
#define MACH_VM_MAX_ADDRESS     ((mach_vm_offset_t) VM_MAX_PAGE_ADDRESS)

#define VM_MIN_ADDRESS          ((vm_offset_t) 0)
#define VM_USRSTACK32           ((vm_offset_t) 0xC0000000)
#define VM_MAX_ADDRESS          ((vm_offset_t) 0xFFFFF000)

#endif  /* _MACH_PPC_VM_PARAM_H_ */
