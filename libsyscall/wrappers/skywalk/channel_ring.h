/* SPDX-License-Identifier: GPL-3.0-only */

#pragma once

#include <stdbool.h>
#include <stdint.h>

typedef struct channel_ring_desc *channel_ring_t;
typedef struct __slot_desc *channel_slot_t;

typedef struct {
    uint16_t sp_flags;
    uint16_t sp_len;
    uint32_t sp_idx;
    uint64_t sp_ext_ptr;
    uint64_t sp_buf_ptr;
    uint64_t sp_mdata_ptr;
    uint32_t reserved[8];
} __attribute__((aligned(8))) slot_prop_t;

/*
 * Each ring is owned by one channel direction. The channel serializes access
 * within a direction. The receive endpoint must have SO_PEEK_OFF set to zero.
 */
#pragma GCC visibility push(hidden)
channel_ring_t skywalk_ring_create(uint32_t capacity, uint16_t buffer_size, bool transmit);
void skywalk_ring_destroy(channel_ring_t ring);
uint32_t skywalk_ring_available(channel_ring_t ring);
channel_slot_t skywalk_ring_next(channel_ring_t ring, channel_slot_t previous, slot_prop_t *properties);
int skywalk_ring_advance(channel_ring_t ring, channel_slot_t slot);
int skywalk_ring_set(channel_ring_t ring, channel_slot_t slot, const slot_prop_t *properties);
int skywalk_ring_sync(channel_ring_t ring, int fd);
void skywalk_ring_bind(channel_ring_t ring, int fd);
void skywalk_ring_refresh(channel_ring_t ring);
#pragma GCC visibility pop
