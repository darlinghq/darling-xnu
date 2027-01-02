// SPDX-License-Identifier: GPL-3.0-only
// Darling-specific exports expected by Darling's own libraries when running on a real XNU kernel
// (DARLING_HOST_XNU) without darlingserver, Linux emulation, or elfcalls.
#include <stdint.h>
#include <stddef.h>

_Static_assert(sizeof(long) == 8 && sizeof(int) == 4, "LP64 expected");

struct tv { long sec; int usec; };
extern int *__error(void);
extern int kqueue(void);
extern int sel(int, void *, void *, void *, struct tv *) __asm__("_select$DARWIN_EXTSN$NOCANCEL");
extern int sel_c(int, void *, void *, void *, struct tv *) __asm__("_select$DARWIN_EXTSN");
extern void __libkernel_init(const void *fns, const char *envp[], const char *apple[], const void *vars);

#define OUT __attribute__((visibility("default")))
#define ERR_EINVAL 22
#define ERR_ENAMETOOLONG 63
#define ERR_ENOSYS 78
#define LINUX_NR_GETCPU 309
#define LINUX_ENOSYS (-38)
#define MAX_VCHROOT_PATH 1024

OUT int __darling_free_host_block(void *p) { (void)p; return 0; }
OUT int __darling_kqueue_internal(void) { return kqueue(); }
OUT int __darling_get_process_responsibility(int pid, int *who) { (void)pid; (void)who; return ERR_ENOSYS; }
OUT int __darling_sandbox_mark_applied(void) { return ERR_ENOSYS; }

// Returns 0 after sleeping, or a BSD errno value; uses select because XNU exposes no nanosleep syscall.
OUT int __darling_nanosleep(int cancelable, int64_t sec, int32_t nsec)
{
	if (sec < 0 || nsec < 0 || nsec >= 1000000000)
		return ERR_EINVAL;
	if (sec == 0 && nsec == 0)
		return 0;
	while (sec >= 100000000) {
		struct tv d = { 100000000, 0 };
		if ((cancelable ? sel_c : sel)(0, 0, 0, 0, &d))
			return *__error();
		sec -= 100000000;
	}
	struct tv t = { sec, (nsec + 999) / 1000 };
	if (t.usec == 1000000) {
		t.sec++;
		t.usec = 0;
	}
	return (cancelable ? sel_c : sel)(0, 0, 0, 0, &t) ? *__error() : 0;
}

// The only Linux syscall remaining in guest libraries is getcpu (309 on x86_64): always report CPU/node 0.
OUT int __linux_syscall(int nr, unsigned *cpu, unsigned *node, ...)
{
#if defined(__x86_64__)
	if (nr != LINUX_NR_GETCPU)
		return LINUX_ENOSYS;
	if (cpu)
		*cpu = 0;
	if (node)
		*node = 0;
	return 0;
#else
	(void)nr; (void)cpu; (void)node;
	return LINUX_ENOSYS;
#endif
}

// On XNU, kqueues belong to the kernel: fork does not inherit them and close destroys them.
OUT void __darling_kqueue_fork_prepare(void) {}
OUT void __darling_kqueue_fork_parent(void) {}
OUT void __darling_kqueue_fork_child(void) {}
OUT void kqueue_atfork(void) {}
OUT void kqueue_closed_fd(int fd) { (void)fd; }
OUT int kqueue_close(int fd) { (void)fd; return 0; }

// darling_fns holds Linux-side callbacks only; forward the rest to XNU's __libkernel_init.
OUT void __darling_libkernel_init(const void *fns, const void *darling_fns, const char *envp[], const char *apple[], const void *vars)
{
	(void)darling_fns;
	__libkernel_init(fns, envp, apple, vars);
}

// Absent elfcalls/darlingserver hooks referenced by Darling frameworks on XNU.
OUT void *_elfcalls = 0;
OUT int __darling_get_platform_identity(void *identity) { (void)identity; return ERR_ENOSYS; }

OUT int __darling_vchroot_expand(const char *path, char *out)
{
	if (!path || !out)
		return -ERR_EINVAL;
	size_t len = 0;
	while (len < MAX_VCHROOT_PATH - 1 && path[len] != '\0')
		len++;
	if (path[len] != '\0')
		return -ERR_ENAMETOOLONG;
	if (out < path) {
		for (size_t i = 0; i <= len; i++)
			out[i] = path[i];
	} else if (out > path) {
		for (size_t i = len + 1; i > 0; i--)
			out[i - 1] = path[i - 1];
	}
	return 0;
}

OUT int __darling_iosurface_retain(int mem, uint32_t hint, uint32_t flags, uint32_t off, uint32_t *id)
{
	(void)mem; (void)hint; (void)flags; (void)off; (void)id;
	return ERR_ENOSYS;
}
OUT int __darling_iosurface_release(uint32_t id) { (void)id; return ERR_ENOSYS; }
OUT int __darling_iosurface_lookup(uint32_t id, int *mem) { (void)id; (void)mem; return ERR_ENOSYS; }
OUT int __darling_iosurface_reopen_memory(int mem, int *out) { (void)mem; (void)out; return ERR_ENOSYS; }
OUT int __darling_iosurface_publish_gpu_buffer(uint32_t id, int buf, void *info, int *pub)
{
	(void)id; (void)buf; (void)info; (void)pub;
	return ERR_ENOSYS;
}
OUT int __darling_iosurface_copy_gpu_buffer(uint32_t id, void *info, int *buf)
{
	(void)id; (void)info; (void)buf;
	return ERR_ENOSYS;
}
OUT int __darling_iosurface_set_usage(uint32_t id, uint32_t usage) { (void)id; (void)usage; return ERR_ENOSYS; }
OUT int __darling_iosurface_create_mach_port(uint32_t id, int mem, uint32_t *port)
{
	(void)id; (void)mem; (void)port;
	return ERR_ENOSYS;
}
OUT int __darling_iosurface_port_use_count(uint32_t id, uint32_t *count) { (void)id; (void)count; return ERR_ENOSYS; }
