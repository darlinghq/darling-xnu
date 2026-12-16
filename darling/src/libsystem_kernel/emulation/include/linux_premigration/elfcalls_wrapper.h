#ifndef _ELFCALLS_WRAPPER_H
#define _ELFCALLS_WRAPPER_H

#include <elfcalls.h>

#include <darling/emulation/common/base.h>

CPP_EXTERN_BEGIN

// Native library loading
void* native_dlopen(const char* path);
char* native_dlerror(void);
void* native_dlsym(void* module, const char* name);
int native_dlclose(void* module);

void native_exit(int ec);

long native_sysconf(int name);
int native_fork(void);
#if defined(__aarch64__)
bool __darling_guest_arm64_hwcaps(uint64_t caps[2]);
#endif

// Native thread wrapping
void* __darling_thread_create(unsigned long stack_size, unsigned long pthobj_size,
			void* entry_point, uintptr_t arg3,
			uintptr_t arg4, uintptr_t arg5, uintptr_t arg6,
			darling_thread_create_callbacks_t callbacks, void* dthread);

int __darling_thread_terminate(void* stackaddr,
			unsigned long freesize, unsigned long pthobj_size);

void* __darling_thread_get_stack(void);

const void* __dserver_socket_address(void);
int __dserver_per_thread_socket(void);
void __darling_elf_postfork_child(void); // see elfcalls.h
void __dserver_per_thread_socket_refresh(void);
void __dserver_close_socket(int socket);

int __dserver_get_process_lifetime_pipe(void);
int __dserver_process_lifetime_pipe_refresh(void);
void __dserver_close_process_lifetime_pipe(int fd);

// For free() of a pointer no malloc zone owns: frees it and returns 1 when it
// is a block of the host heap that the host libraries of a 32-bit program
// allocate from (such as the buffer jpeg_mem_dest() hands its caller), and
// returns 0 otherwise. See free_host_block in elfcalls.h.
VISIBLE
int __darling_free_host_block(void* ptr);

CPP_EXTERN_END

#endif // _ELFCALLS_WRAPPER_H
