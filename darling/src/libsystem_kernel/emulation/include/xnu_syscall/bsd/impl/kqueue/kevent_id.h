/*
 * Copyright (C) 2026 Lubos Dolezel
 */

#ifndef DARLING_KEVENT_ID_H
#define DARLING_KEVENT_ID_H

#include <stddef.h>
#include <stdint.h>

struct kevent_qos_s;

long sys_kevent_id(uint64_t id, const struct kevent_qos_s* changelist, int nchanges,
	struct kevent_qos_s* eventlist, int nevents, void* data_out, size_t* data_available,
	unsigned int flags);

long sys_kqueue_workloop_ctl(uintptr_t cmd, uint64_t options, void* addr, size_t sz);

#endif
