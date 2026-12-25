/* SPDX-License-Identifier: GPL-3.0-only */

#include "channel_attributes.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

enum {
    CHANNEL_ATTR_COUNT = CHANNEL_ATTR_LARGE_BUF_SIZE + 1,
    CHANNEL_KEY_CAPACITY = 1024,
    CHANNEL_THRESHOLD_UNIT_BYTES = 1
};

struct channel_attr {
    uint64_t values[CHANNEL_ATTR_COUNT];
    uint32_t key_length;
    unsigned char key[CHANNEL_KEY_CAPACITY];
};

void skywalk_attr_set_provider_value(channel_attr_t attr, channel_attr_type_t type, uint64_t value)
{
    attr->values[type] = value;
}

bool skywalk_attr_filter_enabled(channel_attr_t attr)
{
    return attr->values[CHANNEL_ATTR_FILTER] != 0;
}

enum attr_access {
    ATTR_UNSUPPORTED,
    ATTR_READ_ONLY,
    ATTR_ENUM_READ_ONLY,
    ATTR_UINT32,
    ATTR_BOOLEAN,
    ATTR_UNIT,
    ATTR_MANUAL_SYNC,
    ATTR_WRITE_ONLY
};

/* Match the attribute access and normalization observed on macOS 26.7.3. */
static const enum attr_access access[CHANNEL_ATTR_COUNT] = {
    [CHANNEL_ATTR_TX_RINGS] = ATTR_READ_ONLY,
    [CHANNEL_ATTR_RX_RINGS] = ATTR_READ_ONLY,
    [CHANNEL_ATTR_TX_SLOTS] = ATTR_READ_ONLY,
    [CHANNEL_ATTR_RX_SLOTS] = ATTR_READ_ONLY,
    [CHANNEL_ATTR_SLOT_BUF_SIZE] = ATTR_READ_ONLY,
    [CHANNEL_ATTR_SLOT_META_SIZE] = ATTR_READ_ONLY,
    [CHANNEL_ATTR_EXCLUSIVE] = ATTR_UINT32,
    [CHANNEL_ATTR_NO_AUTO_SYNC] = ATTR_MANUAL_SYNC,
    [CHANNEL_ATTR_TX_LOWAT_UNIT] = ATTR_UNIT,
    [CHANNEL_ATTR_TX_LOWAT_VALUE] = ATTR_UINT32,
    [CHANNEL_ATTR_RX_LOWAT_UNIT] = ATTR_UNIT,
    [CHANNEL_ATTR_RX_LOWAT_VALUE] = ATTR_UINT32,
    [CHANNEL_ATTR_NEXUS_TYPE] = ATTR_ENUM_READ_ONLY,
    [CHANNEL_ATTR_NEXUS_EXTENSIONS] = ATTR_READ_ONLY,
    [CHANNEL_ATTR_NEXUS_MHINTS] = ATTR_READ_ONLY,
    [CHANNEL_ATTR_NEXUS_IFINDEX] = ATTR_READ_ONLY,
    [CHANNEL_ATTR_NEXUS_STATS_SIZE] = ATTR_READ_ONLY,
    [CHANNEL_ATTR_NEXUS_FLOWADV_MAX] = ATTR_READ_ONLY,
    [CHANNEL_ATTR_NEXUS_META_TYPE] = ATTR_READ_ONLY,
    [CHANNEL_ATTR_NEXUS_META_SUBTYPE] = ATTR_READ_ONLY,
    [CHANNEL_ATTR_NEXUS_CHECKSUM_OFFLOAD] = ATTR_READ_ONLY,
    [CHANNEL_ATTR_USER_PACKET_POOL] = ATTR_BOOLEAN,
    [CHANNEL_ATTR_NEXUS_ADV_SIZE] = ATTR_READ_ONLY,
    [CHANNEL_ATTR_NEXUS_DEFUNCT_OK] = ATTR_BOOLEAN,
    [CHANNEL_ATTR_FILTER] = ATTR_WRITE_ONLY,
    [CHANNEL_ATTR_EVENT_RING] = ATTR_BOOLEAN,
    [CHANNEL_ATTR_MAX_FRAGS] = ATTR_READ_ONLY,
    [CHANNEL_ATTR_NUM_BUFFERS] = ATTR_READ_ONLY,
    [CHANNEL_ATTR_LOW_LATENCY] = ATTR_BOOLEAN,
    [CHANNEL_ATTR_LARGE_BUF_SIZE] = ATTR_READ_ONLY
};

channel_attr_t os_channel_attr_create(void)
{
    channel_attr_t attr = calloc(1, sizeof(*attr));
    if (attr) {
        attr->values[CHANNEL_ATTR_NO_AUTO_SYNC] = 1;
    }
    return attr;
}

channel_attr_t os_channel_attr_clone(channel_attr_t attr)
{
    if (!attr) {
        return os_channel_attr_create();
    }
    channel_attr_t clone = malloc(sizeof(*clone));
    if (clone) {
        *clone = *attr;
    }
    return clone;
}

int os_channel_attr_get(channel_attr_t attr, channel_attr_type_t type, uint64_t *value)
{
    if (!attr || !value || (unsigned)type >= CHANNEL_ATTR_COUNT ||
        access[type] == ATTR_UNSUPPORTED || access[type] == ATTR_WRITE_ONLY) {
        return EINVAL;
    }
    *value = attr->values[type];
    return 0;
}

int os_channel_attr_set(channel_attr_t attr, channel_attr_type_t type, uint64_t value)
{
    if (!attr || (unsigned)type >= CHANNEL_ATTR_COUNT) {
        return EINVAL;
    }
    switch (access[type]) {
    case ATTR_READ_ONLY:
        return ENOTSUP;
    case ATTR_UNSUPPORTED:
    case ATTR_ENUM_READ_ONLY:
        return EINVAL;
    case ATTR_MANUAL_SYNC:
        return value ? 0 : ENOTSUP;
    case ATTR_UNIT:
        if (value > CHANNEL_THRESHOLD_UNIT_BYTES) {
            return EINVAL;
        }
        break;
    case ATTR_UINT32:
        value = (uint32_t)value;
        break;
    case ATTR_BOOLEAN:
    case ATTR_WRITE_ONLY:
        value = value != 0;
        break;
    }
    attr->values[type] = value;
    return 0;
}

int os_channel_attr_get_key(channel_attr_t attr, void *key, uint32_t *length)
{
    if (!attr || !length) {
        return EINVAL;
    }
    if (key) {
        if (*length < attr->key_length) {
            return ENOMEM;
        }
        memcpy(key, attr->key, attr->key_length);
    }
    *length = attr->key_length;
    return 0;
}

int os_channel_attr_set_key(channel_attr_t attr, const void *key, uint32_t length)
{
    if (!attr || length > CHANNEL_KEY_CAPACITY || (length && !key)) {
        return EINVAL;
    }
    memset(attr->key, 0, sizeof(attr->key));
    if (length) {
        memcpy(attr->key, key, length);
    }
    attr->key_length = length;
    return 0;
}

void os_channel_attr_destroy(channel_attr_t attr)
{
    free(attr);
}
