/* SPDX-License-Identifier: GPL-3.0-only */
/* Copyright (C) 2026 Lubos Dolezel */

#ifndef DARLING_EMULATION_WORK_INTERVAL_CTL_H
#define DARLING_EMULATION_WORK_INTERVAL_CTL_H

#include <stddef.h>
#include <stdint.h>

long sys_work_interval_ctl(uint32_t operation, uint64_t interval, void* argument, size_t length);

#endif
