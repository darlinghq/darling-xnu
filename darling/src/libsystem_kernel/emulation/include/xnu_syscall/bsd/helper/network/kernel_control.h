/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (C) 2026 Lubos Dolezel */
#pragma once

#include <stdint.h>

int kernel_control_open(int type, int protocol);
int kernel_control_query(int fd, uint32_t *unit);
int kernel_control_connect(int fd, const void *address, int length);
int kernel_control_getsockopt(int fd, int option, void *value, int *length);
int kernel_control_setsockopt(int fd, int option, const void *value, int length);
int kernel_control_ioctl(int fd, void *argument);
