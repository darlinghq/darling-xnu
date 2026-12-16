/* SPDX-License-Identifier: GPL-3.0-only */
/* Copyright (C) 2026 Lubos Dolezel */

#include <darling/emulation/xnu_syscall/bsd/impl/bsdthread/work_interval_ctl.h>
#include <darling/emulation/conversion/errno.h>
#include <darlingserver/rpc.h>

long sys_work_interval_ctl(uint32_t operation, uint64_t interval, void* argument, size_t length)
{
	int32_t darwin_errno = 0;
	int result = dserver_rpc_work_interval_ctl(operation, interval, argument, length, &darwin_errno);
	return result < 0 ? errno_linux_to_bsd(result) : -darwin_errno;
}
