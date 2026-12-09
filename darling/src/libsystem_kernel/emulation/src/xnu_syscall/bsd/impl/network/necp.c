#include <darling/emulation/xnu_syscall/bsd/impl/network/necp.h>

#include <sys/errno.h>

// Network Extension Control Policy (NECP) is a kernel facility that Darling does not provide. Its calls (syscalls 501
// and 502) are not documented in any manual page; the syscall table of the xnu sources (bsd/kern/syscalls.master)
// lists them under a build option and, in a kernel built without it, as calls that fail with ENOSYS. Fail the same
// way here, but without the "Unimplemented syscall" report that a call missing from the table prints: a program that
// asks for a NECP descriptor repeatedly gets one report per call, and a long-running one fills its output with them.
// Test: darling/tests/necp-syscalls.c

long sys_necp_open(int flags)
{
	(void) flags;
	return -ENOSYS;
}

long sys_necp_client_action(int necp_fd, uint32_t action, uint8_t* client_id, size_t client_id_len, uint8_t* buffer, size_t buffer_size)
{
	(void) necp_fd;
	(void) action;
	(void) client_id;
	(void) client_id_len;
	(void) buffer;
	(void) buffer_size;
	return -ENOSYS;
}
