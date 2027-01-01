/*
 * Copyright (c) 2010 Apple Inc. All rights reserved.
 *
 * @APPLE_OSREFERENCE_LICENSE_HEADER_START@
 *
 * This file contains Original Code and/or Modifications of Original Code
 * as defined in and that are subject to the Apple Public Source License
 * Version 2.0 (the 'License'). You may not use this file except in
 * compliance with the License. The rights granted to you under the License
 * may not be used to create, or enable the creation or redistribution of,
 * unlawful or unlicensed copies of an Apple operating system, or to
 * circumvent, violate, or enable the circumvention or violation of, any
 * terms of an Apple operating system software license agreement.
 *
 * Please obtain a copy of the License at
 * http://www.opensource.apple.com/apsl/ and read it before using this file.
 *
 * The Original Code and all software distributed under the License are
 * distributed on an 'AS IS' basis, WITHOUT WARRANTY OF ANY KIND, EITHER
 * EXPRESS OR IMPLIED, AND APPLE HEREBY DISCLAIMS ALL SUCH WARRANTIES,
 * INCLUDING WITHOUT LIMITATION, ANY WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE, QUIET ENJOYMENT OR NON-INFRINGEMENT.
 * Please see the License for the specific language governing rights and
 * limitations under the License.
 *
 * @APPLE_OSREFERENCE_LICENSE_HEADER_END@
 */

#include <TargetConditionals.h>
#include <stdbool.h>
#include <strings.h>
#include <unistd.h>
#include <mach/vm_page_size.h>
#include "_libkernel_init.h"

#if defined(DARLING) && !defined(DARLING_HOST_XNU)
extern int mach_init(const char** applep);
extern void sigexc_setup(void);
#else
extern int mach_init(void);
#endif

#if TARGET_OS_OSX

#if !defined(__i386__)

#include "system-version-compat-support.h"
#include <sys/sysctl.h>

extern bool _system_version_compat_check_path_suffix(const char *orig_path);
extern int _system_version_compat_open_shim(int opened_fd, int openat_fd, const char *orig_path, int oflag, mode_t mode,
    int (*close_syscall)(int), int (*open_syscall)(const char *, int, mode_t),
    int (*openat_syscall)(int, const char *, int, mode_t),
    int (*fcntl_syscall)(int, int, long));

extern bool (*system_version_compat_check_path_suffix)(const char *orig_path);
extern int (*system_version_compat_open_shim)(int opened_fd, int openat_fd, const char *orig_path, int oflag, mode_t mode,
    int (*close_syscall)(int), int (*open_syscall)(const char *, int, mode_t),
    int (*openat_syscall)(int, const char *, int, mode_t),
    int (*fcntl_syscall)(int, int, long));

extern system_version_compat_mode_t system_version_compat_mode;

int  __sysctlbyname(const char *name, size_t namelen, void *oldp, size_t *oldlenp, void *newp, size_t newlen);
#endif /* !defined(__i386__) */

__attribute__((visibility("default")))
extern bool _os_xbs_chrooted;
bool _os_xbs_chrooted;
#endif /* TARGET_OS_OSX */

/* dlsym() funcptr is for legacy support in exc_catcher */
void* (*_dlsym)(void*, const char*) __attribute__((visibility("hidden")));

__attribute__((visibility("hidden")))
_libkernel_functions_t _libkernel_functions;


#if defined(DARLING) && !defined(DARLING_HOST_XNU)
__attribute__((visibility("hidden")))
_darling_libkernel_functions_t _darling_libkernel_functions;

void
__darling_libkernel_init(_libkernel_functions_t fns,
    _darling_libkernel_functions_t darling_fns, const char *envp[],
    const char *apple[], const struct ProgramVars *vars)
{
	_darling_libkernel_functions = darling_fns;
	__libkernel_init(fns, envp, apple, vars);
}

// reads the kill switch of in-process psynch (emulation/.../psynch/psynch_inproc.c)
extern void psynch_inproc_init(const char* envp[]);
// reads the kill switch of in-process Mach messaging (emulation/.../mach/impl/mach_sq.c)
extern void mach_sq_init(const char* envp[]);
// how long a thread looks for darlingserver's reply before it sleeps (emulation/.../resources/dserver-rpc-defs.c)
extern void dserver_rpc_spin_init(const char* envp[]);
// reads the switch of the arm64 instruction emulation (emulation/.../signal/arm64_insn_emu.c)
extern void arm64_insn_emu_init(const char* envp[]);
#ifdef __ppc__
// takes _cpu_capabilities and _cpu_has_altivec from the commpage (ppc/darling_ppc_support.c)
extern void _init_cpu_capabilities(void);
#endif
#endif

void
__libkernel_init(_libkernel_functions_t fns,
    const char *envp[] __attribute__((unused)),
    const char *apple[] __attribute__((unused)),
    const struct ProgramVars *vars __attribute__((unused)))
{
	_libkernel_functions = fns;
	if (fns->dlsym) {
		_dlsym = fns->dlsym;
	}

#if defined(DARLING) && !defined(DARLING_HOST_XNU)
	mach_init(apple);
#ifdef __ppc__
	_init_cpu_capabilities();
#endif
	sigexc_setup();
	psynch_inproc_init(envp);
	mach_sq_init(envp);
	dserver_rpc_spin_init(envp);
	arm64_insn_emu_init(envp);
#else
	mach_init();
#endif
#if TARGET_OS_OSX
	for (size_t i = 0; envp[i]; i++) {

#if defined(__i386__) || defined(__x86_64__)
		const char *VM_KERNEL_PAGE_SHIFT_ENV = "VM_KERNEL_PAGE_SIZE_4K=1";
		if (vm_kernel_page_shift != 12 && strcmp(VM_KERNEL_PAGE_SHIFT_ENV, envp[i]) == 0) {
			vm_kernel_page_shift = 12;
			vm_kernel_page_size = 1 << vm_kernel_page_shift;
			vm_kernel_page_mask = vm_kernel_page_size - 1;
		}
#endif /* defined(__i386__) || defined(__x86_64__) */
	}
#endif /* TARGET_OS_OSX */
}

void
__libkernel_init_late(_libkernel_late_init_config_t config)
{
	if (config->version >= 1) {
#if TARGET_OS_OSX && !defined(__i386__)
		if (config->enable_system_version_compat) {
			/* enable the version compatibility shim for this process (macOS only) */

			/* first hook up the shims we reference from open{at}() */
			system_version_compat_check_path_suffix = _system_version_compat_check_path_suffix;
			system_version_compat_open_shim = _system_version_compat_open_shim;

			system_version_compat_mode = SYSTEM_VERSION_COMPAT_MODE_MACOSX;

			/*
			 * tell the kernel the shim is enabled for this process so it can shim any
			 * necessary sysctls
			 */
			int enable = 1;
			__sysctlbyname("kern.system_version_compat", strlen("kern.system_version_compat"),
			    NULL, NULL, &enable, sizeof(enable));
		} else if ((config->version >= 2) && config->enable_ios_version_compat) {
			/* enable the iOS ProductVersion compatibility shim for this process */

			/* first hook up the shims we reference from open{at}() */
			system_version_compat_check_path_suffix = _system_version_compat_check_path_suffix;
			system_version_compat_open_shim = _system_version_compat_open_shim;

			system_version_compat_mode = SYSTEM_VERSION_COMPAT_MODE_IOS;

			/*
			 * We don't currently shim any sysctls for iOS apps running on macOS so we
			 * don't need to inform the kernel that this app has the SystemVersion shim enabled.
			 */
		}
#endif /* TARGET_OS_OSX && !defined(__i386__) */
	}
}
