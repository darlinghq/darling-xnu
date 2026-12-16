/* SPDX-License-Identifier: GPL-3.0-only */

#pragma once

#include <stdbool.h>
#include <stdint.h>

typedef struct channel_attr *channel_attr_t;

/* Skywalk channel attribute selectors are part of the Darwin ABI. */
typedef enum {
    CHANNEL_ATTR_TX_RINGS = 0,
    CHANNEL_ATTR_RX_RINGS = 1,
    CHANNEL_ATTR_TX_SLOTS = 2,
    CHANNEL_ATTR_RX_SLOTS = 3,
    CHANNEL_ATTR_SLOT_BUF_SIZE = 4,
    CHANNEL_ATTR_SLOT_META_SIZE = 5,
    CHANNEL_ATTR_EXCLUSIVE = 6,
    CHANNEL_ATTR_NO_AUTO_SYNC = 7,
    CHANNEL_ATTR_TX_LOWAT_UNIT = 9,
    CHANNEL_ATTR_TX_LOWAT_VALUE = 10,
    CHANNEL_ATTR_RX_LOWAT_UNIT = 11,
    CHANNEL_ATTR_RX_LOWAT_VALUE = 12,
    CHANNEL_ATTR_NEXUS_TYPE = 13,
    CHANNEL_ATTR_NEXUS_EXTENSIONS = 14,
    CHANNEL_ATTR_NEXUS_MHINTS = 15,
    CHANNEL_ATTR_NEXUS_IFINDEX = 18,
    CHANNEL_ATTR_NEXUS_STATS_SIZE = 19,
    CHANNEL_ATTR_NEXUS_FLOWADV_MAX = 20,
    CHANNEL_ATTR_NEXUS_META_TYPE = 21,
    CHANNEL_ATTR_NEXUS_META_SUBTYPE = 22,
    CHANNEL_ATTR_NEXUS_CHECKSUM_OFFLOAD = 23,
    CHANNEL_ATTR_USER_PACKET_POOL = 24,
    CHANNEL_ATTR_NEXUS_ADV_SIZE = 25,
    CHANNEL_ATTR_NEXUS_DEFUNCT_OK = 26,
    CHANNEL_ATTR_FILTER = 27,
    CHANNEL_ATTR_EVENT_RING = 28,
    CHANNEL_ATTR_MAX_FRAGS = 29,
    CHANNEL_ATTR_NUM_BUFFERS = 30,
    CHANNEL_ATTR_LOW_LATENCY = 31,
    CHANNEL_ATTR_LARGE_BUF_SIZE = 32
} channel_attr_type_t;

channel_attr_t os_channel_attr_create(void);
channel_attr_t os_channel_attr_clone(channel_attr_t attr);
int os_channel_attr_get(channel_attr_t attr, channel_attr_type_t type, uint64_t *value);
int os_channel_attr_set(channel_attr_t attr, channel_attr_type_t type, uint64_t value);
int os_channel_attr_get_key(channel_attr_t attr, void *key, uint32_t *length);
int os_channel_attr_set_key(channel_attr_t attr, const void *key, uint32_t length);
void os_channel_attr_destroy(channel_attr_t attr);

__attribute__((visibility("hidden")))
void skywalk_attr_set_provider_value(channel_attr_t attr, channel_attr_type_t type, uint64_t value);
__attribute__((visibility("hidden")))
bool skywalk_attr_filter_enabled(channel_attr_t attr);
