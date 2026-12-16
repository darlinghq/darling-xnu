/* SPDX-License-Identifier: GPL-3.0-only */
/* Copyright (C) 2026 Lubos Dolezel */

#include "channel.h"

#include <errno.h>
#include <poll.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

__attribute__((visibility("hidden"))) extern int darling_skywalk_open(const unsigned char id[16], uint32_t port);

/* The UTUN kernel pipe has one ring per direction with the published defaults. */
enum {
    utun_ring_id = 0,
    utun_ring_slots = 64,
    utun_buffer_size = 2048,
    nexus_type_kernel_pipe = 1
};

struct channel {
    int fd;
    channel_ring_t tx;
    channel_ring_t rx;
};

static int check_attributes(channel_attr_t attributes)
{
    if (!attributes)
        return 0;
    if (skywalk_attr_filter_enabled(attributes))
        return ENOTSUP;

    static const channel_attr_type_t unsupported[] = {
        CHANNEL_ATTR_USER_PACKET_POOL, CHANNEL_ATTR_EVENT_RING,
        CHANNEL_ATTR_LOW_LATENCY, CHANNEL_ATTR_TX_LOWAT_VALUE, CHANNEL_ATTR_RX_LOWAT_VALUE,
        CHANNEL_ATTR_TX_LOWAT_UNIT, CHANNEL_ATTR_RX_LOWAT_UNIT
    };
    for (size_t i = 0; i < sizeof unsupported / sizeof *unsupported; ++i) {
        uint64_t value;
        if (os_channel_attr_get(attributes, unsupported[i], &value) == 0 && value)
            return ENOTSUP;
    }
    uint32_t key_length = 0;
    int error = os_channel_attr_get_key(attributes, NULL, &key_length);
    return error ? error : key_length ? ENOTSUP : 0;
}

channel_t os_channel_create_extended(const uuid_t id, nexus_port_t port,
    ring_dir_t direction, ring_id_t ring, channel_attr_t attributes)
{
    static const uuid_t zero = {0};
    if (!id || memcmp(id, zero, sizeof zero) == 0 ||
        (unsigned)direction > CHANNEL_DIR_RX || (ring != CHANNEL_RING_ID_ANY && ring != utun_ring_id)) {
        errno = EINVAL;
        return NULL;
    }

    int error = check_attributes(attributes);
    if (error) {
        errno = error;
        return NULL;
    }

    channel_t channel = calloc(1, sizeof *channel);
    if (!channel)
        return NULL;
    channel->fd = -1;
    if (direction != CHANNEL_DIR_RX)
        channel->tx = skywalk_ring_create(utun_ring_slots - 1, utun_buffer_size, true);
    if (direction != CHANNEL_DIR_TX)
        channel->rx = skywalk_ring_create(utun_ring_slots - 1, utun_buffer_size, false);
    if ((!channel->tx && direction != CHANNEL_DIR_RX) ||
        (!channel->rx && direction != CHANNEL_DIR_TX)) {
        error = ENOMEM;
        goto cleanup;
    }

    int fd = darling_skywalk_open(id, port);
    if (fd < 0) {
        error = -fd;
        goto cleanup;
    }
    channel->fd = fd;
    if (channel->rx)
        skywalk_ring_bind(channel->rx, fd);
    if (attributes)
        os_channel_read_attr(channel, attributes);
    return channel;

cleanup:
    os_channel_destroy(channel);
    errno = error;
    return NULL;
}

channel_t os_channel_create(const uuid_t id, nexus_port_t port)
{
    return os_channel_create_extended(id, port, CHANNEL_DIR_TX_RX, CHANNEL_RING_ID_ANY, NULL);
}

void os_channel_destroy(channel_t channel)
{
    if (!channel)
        return;
    if (channel->fd >= 0)
        close(channel->fd);
    skywalk_ring_destroy(channel->tx);
    skywalk_ring_destroy(channel->rx);
    free(channel);
}

int os_channel_get_fd(channel_t channel)
{
    return channel ? channel->fd : -1;
}

int os_channel_is_defunct(channel_t channel)
{
    if (!channel)
        return 1;
    struct pollfd descriptor = {channel->fd, 0, 0};
    return poll(&descriptor, 1, 0) > 0 && (descriptor.revents & (POLLERR | POLLHUP | POLLNVAL));
}

int os_channel_read_attr(channel_t channel, channel_attr_t attributes)
{
    if (!channel || !attributes)
        return EINVAL;
    if (os_channel_is_defunct(channel)) {
        errno = ENXIO;
        return -1;
    }
    skywalk_attr_set_provider_value(attributes, CHANNEL_ATTR_TX_RINGS, channel->tx != NULL);
    skywalk_attr_set_provider_value(attributes, CHANNEL_ATTR_RX_RINGS, channel->rx != NULL);
    skywalk_attr_set_provider_value(attributes, CHANNEL_ATTR_TX_SLOTS, channel->tx ? utun_ring_slots : 0);
    skywalk_attr_set_provider_value(attributes, CHANNEL_ATTR_RX_SLOTS, channel->rx ? utun_ring_slots : 0);
    skywalk_attr_set_provider_value(attributes, CHANNEL_ATTR_SLOT_BUF_SIZE, utun_buffer_size);
    skywalk_attr_set_provider_value(attributes, CHANNEL_ATTR_NEXUS_TYPE, nexus_type_kernel_pipe);
    skywalk_attr_set_provider_value(attributes, CHANNEL_ATTR_MAX_FRAGS, 1);
    skywalk_attr_set_provider_value(attributes, CHANNEL_ATTR_EXCLUSIVE, 1);
    return 0;
}

int os_channel_sync(channel_t channel, sync_mode_t mode)
{
    if (!channel || (mode != CHANNEL_SYNC_TX && mode != CHANNEL_SYNC_RX))
        return EINVAL;

    channel_ring_t ring = mode == CHANNEL_SYNC_TX ? channel->tx : channel->rx;
    if (!ring)
        return 0;
    int error = skywalk_ring_sync(ring, channel->fd);
    if (!error)
        return 0;

    errno = error;
    return -1;
}

ring_id_t os_channel_ring_id(channel_t channel, ring_id_type_t type)
{
    if (!channel || (unsigned)type > CHANNEL_LAST_RX_RING)
        return CHANNEL_RING_ID_ANY;
    channel_ring_t ring = type <= CHANNEL_LAST_TX_RING ? channel->tx : channel->rx;
    return ring ? utun_ring_id : CHANNEL_RING_ID_ANY;
}

channel_ring_t os_channel_tx_ring(channel_t channel, ring_id_t ring)
{
    return channel && ring == utun_ring_id ? channel->tx : NULL;
}

channel_ring_t os_channel_rx_ring(channel_t channel, ring_id_t ring)
{
    return channel && ring == utun_ring_id ? channel->rx : NULL;
}

uint32_t os_channel_available_slot_count(channel_ring_t ring)
{
    if (!ring)
        return 0;
    skywalk_ring_refresh(ring);
    return skywalk_ring_available(ring);
}

channel_slot_t os_channel_get_next_slot(channel_ring_t ring, channel_slot_t previous, slot_prop_t *properties)
{
    if (!ring)
        return NULL;
    if (!previous)
        skywalk_ring_refresh(ring);
    return skywalk_ring_next(ring, previous, properties);
}

int os_channel_advance_slot(channel_ring_t ring, channel_slot_t slot)
{
    return ring ? skywalk_ring_advance(ring, slot) : EINVAL;
}

void os_channel_set_slot_properties(channel_ring_t ring, channel_slot_t slot, const slot_prop_t *properties)
{
    if (ring && skywalk_ring_set(ring, slot, properties) == EINVAL)
        abort();
}
