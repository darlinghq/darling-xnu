/* SPDX-License-Identifier: GPL-3.0-only */
/* Copyright (C) 2026 Lubos Dolezel */
#pragma once

#include <uuid/uuid.h>

#include "channel_attributes.h"
#include "channel_ring.h"

typedef struct channel *channel_t;
typedef uint32_t ring_id_t;
typedef uint16_t nexus_port_t;

#define CHANNEL_RING_ID_ANY UINT32_MAX

typedef enum {
    CHANNEL_DIR_TX_RX,
    CHANNEL_DIR_TX,
    CHANNEL_DIR_RX
} ring_dir_t;

typedef enum {
    CHANNEL_FIRST_TX_RING,
    CHANNEL_LAST_TX_RING,
    CHANNEL_FIRST_RX_RING,
    CHANNEL_LAST_RX_RING
} ring_id_type_t;

typedef enum {
    CHANNEL_SYNC_TX,
    CHANNEL_SYNC_RX
} sync_mode_t;

channel_t os_channel_create(const uuid_t id, nexus_port_t port);
channel_t os_channel_create_extended(const uuid_t id, nexus_port_t port,
    ring_dir_t direction, ring_id_t ring, channel_attr_t attributes);
void os_channel_destroy(channel_t channel);
int os_channel_get_fd(channel_t channel);
int os_channel_is_defunct(channel_t channel);
int os_channel_read_attr(channel_t channel, channel_attr_t attributes);
int os_channel_sync(channel_t channel, sync_mode_t mode);
ring_id_t os_channel_ring_id(channel_t channel, ring_id_type_t type);
channel_ring_t os_channel_tx_ring(channel_t channel, ring_id_t ring);
channel_ring_t os_channel_rx_ring(channel_t channel, ring_id_t ring);
uint32_t os_channel_available_slot_count(channel_ring_t ring);
channel_slot_t os_channel_get_next_slot(channel_ring_t ring, channel_slot_t previous, slot_prop_t *properties);
int os_channel_advance_slot(channel_ring_t ring, channel_slot_t slot);
void os_channel_set_slot_properties(channel_ring_t ring, channel_slot_t slot, const slot_prop_t *properties);
