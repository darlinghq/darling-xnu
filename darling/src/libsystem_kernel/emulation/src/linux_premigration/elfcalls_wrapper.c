#include <darling/emulation/linux_premigration/elfcalls_wrapper.h>

#include <elfcalls.h>
#include <dlfcn.h>

#include <darling/emulation/common/simple.h>
#include <darling/emulation/conversion/duct_errno.h>

extern struct elf_calls* _elfcalls;

#if defined(__aarch64__)
// On ARM64 the loader states how large its table is (see elfcalls_size.h), and
// members past that size are not used: a loader built without a member leaves
// whatever follows its table in that slot.
extern size_t _elfcalls_size;

#define ELFCALLS_HAS_FIELD(field) (_elfcalls && \
	_elfcalls_size >= __builtin_offsetof(struct elf_calls, field) + sizeof(_elfcalls->field))
#endif

struct elf_calls* elfcalls(void)
{
	if (!_elfcalls)
	{
		//void* module = dlopen("/usr/lib/darling/libelfloader.dylib", RTLD_NOW);
		// if (!module)
		//	__simple_printf("Load error: %s\n", dlerror());

		// struct elf_calls** ptr = (struct elf_calls**) dlsym(module, "_elfcalls");
		// __simple_printf("_elfcalls is at %p\n", ptr);
		// __simple_printf("*_elfcalls = %p\n", *ptr);
		//_elfcalls = *(struct elf_calls**) dlsym(module, "_elfcalls");
		__simple_printf("elfcalls not found?\n");
		__simple_abort();
	}
	return _elfcalls;
}

void native_exit(int ec)
{
	if (_elfcalls)
		_elfcalls->exit(ec);
}

long native_sysconf(int name)
{
	if (_elfcalls)
		return _elfcalls->sysconf(name);
	return -1;
}

#if defined(__aarch64__)
bool __darling_guest_arm64_hwcaps(uint64_t caps[2])
{
#if defined(DARLING_ELFCALLS_HAS_ARM64_GUEST_HWCAP)
	if (!_elfcalls || _elfcalls_size < sizeof(struct arm64_elf_calls))
		return false;
	const struct arm64_elf_calls* calls = (const struct arm64_elf_calls*)_elfcalls;
	if (!calls->guest_hwcap)
		return false;
	caps[0] = ELFCALL(calls, guest_hwcap)(0);
	caps[1] = ELFCALL(calls, guest_hwcap)(1);
	return true;
#else
	(void)caps;
	return false;
#endif
}
#endif

int native_fork(void)
{
#if defined(__aarch64__)
	// The caller reports the error like any failed fork.
	if (!ELFCALLS_HAS_FIELD(native_fork) || !_elfcalls->native_fork)
		return -LINUX_ENOSYS;
	return _elfcalls->native_fork();
#else
	return elfcalls()->native_fork();
#endif
}

void* __darling_thread_create(unsigned long stack_size, unsigned long pthobj_size,
			void* entry_point, uintptr_t arg3,
			uintptr_t arg4, uintptr_t arg5, uintptr_t arg6,
			darling_thread_create_callbacks_t callbacks, void* dthread)
{
	return elfcalls()->darling_thread_create(stack_size, pthobj_size, entry_point,
			arg3, arg4, arg5, arg6, callbacks, dthread);
}

int __darling_thread_terminate(void* stackaddr,
			unsigned long freesize, unsigned long pthobj_size)
{
	return elfcalls()->darling_thread_terminate(stackaddr, freesize, pthobj_size);
}

void* __darling_thread_get_stack(void)
{
	return elfcalls()->darling_thread_get_stack();
}

void* native_dlopen(const char* path)
{
	return elfcalls()->dlopen(path);
}

char* native_dlerror(void)
{
	return elfcalls()->dlerror();
}

void* native_dlsym(void* module, const char* name)
{
	return elfcalls()->dlsym(module, name);
}

int native_dlclose(void* module)
{
	return elfcalls()->dlclose(module);
}

const void* __dserver_socket_address(void) {
	return elfcalls()->dserver_socket_address();
};

int __dserver_per_thread_socket(void) {
	return elfcalls()->dserver_per_thread_socket();
};

// mldr's locks reset in a fork's child (see elfcalls.h)
void __darling_elf_postfork_child(void) {
	if (elfcalls()->postfork_child)
		elfcalls()->postfork_child();
}

void __dserver_per_thread_socket_refresh(void) {
	return elfcalls()->dserver_per_thread_socket_refresh();
};

void __dserver_close_socket(int socket) {
	return elfcalls()->dserver_close_socket(socket);
};

int __dserver_get_process_lifetime_pipe() {
	return elfcalls()->dserver_get_process_lifetime_pipe();
}

int __dserver_process_lifetime_pipe_refresh(void) {
	return elfcalls()->dserver_process_lifetime_pipe_refresh();
};

void __dserver_close_process_lifetime_pipe(int fd) {
	return elfcalls()->dserver_close_process_lifetime_pipe(fd);
};

#if defined(__i386__)
__attribute__((visibility("hidden")))
long __linux_syscall_kernel(long a1, long a2, long a3, long a4, long a5, long a6, int nr);

// linux_syscall() comes here for rt_sigaction, rt_sigprocmask and sigaltstack. A loader that runs
// this code in the processor's compatibility mode inside a 64-bit process installs the handlers
// itself (see linux_signal_syscall in elfcalls.h); otherwise they go to the kernel.
__attribute__((visibility("hidden")))
long __linux_signal_syscall(long a1, long a2, long a3, long a4, long a5, long a6, int nr)
{
	if (_elfcalls && _elfcalls->linux_signal_syscall)
		return _elfcalls->linux_signal_syscall(nr, a1, a2, a3, a4);
	return __linux_syscall_kernel(a1, a2, a3, a4, a5, a6, nr);
}
#endif

int __darling_free_host_block(void* ptr) {
#if defined(__aarch64__)
	if (!ELFCALLS_HAS_FIELD(free_host_block))
		return 0;
#endif
	if (!_elfcalls || !_elfcalls->free_host_block)
		return 0;
	return ELFCALL(_elfcalls, free_host_block)(ptr);
}
