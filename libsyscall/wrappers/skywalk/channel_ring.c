/* SPDX-License-Identifier: GPL-3.0-only */

#include "channel_ring.h"

#include <errno.h>
#include <stdlib.h>
#include <sys/socket.h>
#include <sys/uio.h>

struct __slot_desc {
    uint16_t length;
};

struct channel_ring_desc {
    uint32_t size;
    uint32_t begin;
    uint32_t cursor;
    uint32_t end;
    uint32_t buffer_stride;
    uint16_t buffer_size;
    bool transmit;
    int fd;
    int error;
    unsigned char *buffers;
    struct __slot_desc slots[];
};

enum { SKYWALK_FRAME_VERSION = 1 };

channel_ring_t skywalk_ring_create(uint32_t capacity, uint16_t buffer_size, bool transmit)
{
    uint32_t stride = ((uint32_t)buffer_size + 7) & ~7U;
    size_t max_slots = (SIZE_MAX - sizeof(struct channel_ring_desc)) /
        (sizeof(struct __slot_desc) + (size_t)stride);
    if (!capacity || !buffer_size || capacity >= max_slots || capacity == UINT32_MAX) {
        errno = EINVAL;
        return NULL;
    }
    uint32_t size = capacity + 1;
    channel_ring_t ring = calloc(1, sizeof(*ring) + size * sizeof(*ring->slots));
    if (!ring) {
        return NULL;
    }
    ring->buffers = malloc(size * (size_t)stride);
    if (!ring->buffers) {
        free(ring);
        return NULL;
    }
    ring->size = size;
    ring->transmit = transmit;
    ring->fd = -1;
    ring->buffer_stride = stride;
    ring->buffer_size = buffer_size;
    ring->end = transmit ? capacity : 0;
    return ring;
}

void skywalk_ring_destroy(channel_ring_t ring)
{
    if (ring) {
        free(ring->buffers);
        free(ring);
    }
}

static uint32_t next_index(channel_ring_t ring, uint32_t index)
{
    return index + 1 == ring->size ? 0 : index + 1;
}

static uint32_t distance(channel_ring_t ring, uint32_t start, uint32_t end)
{
    return end >= start ? end - start : ring->size - start + end;
}

static unsigned char *buffer_at(channel_ring_t ring, uint32_t index)
{
    return ring->buffers + index * (size_t)ring->buffer_stride;
}

static bool index_of(channel_ring_t ring, channel_slot_t slot, uint32_t *index)
{
    uintptr_t base = (uintptr_t)ring->slots;
    uintptr_t pointer = (uintptr_t)slot;
    if (pointer < base || (pointer - base) % sizeof(*slot)) {
        return false;
    }
    uintptr_t offset = (pointer - base) / sizeof(*slot);
    if (offset >= ring->size ||
        distance(ring, ring->cursor, offset) >= distance(ring, ring->cursor, ring->end)) {
        return false;
    }
    *index = offset;
    return true;
}

uint32_t skywalk_ring_available(channel_ring_t ring)
{
    return ring->error ? 0 : distance(ring, ring->cursor, ring->end);
}

channel_slot_t skywalk_ring_next(channel_ring_t ring, channel_slot_t previous, slot_prop_t *properties)
{
    uint32_t index = ring->cursor;
    if (ring->error) {
        return NULL;
    }
    if (previous) {
        if (!index_of(ring, previous, &index)) {
            return NULL;
        }
        index = next_index(ring, index);
    }
    if (index == ring->end) {
        return NULL;
    }
    if (properties) {
        *properties = (slot_prop_t) {
            .sp_len = ring->transmit ? ring->buffer_size : ring->slots[index].length,
            .sp_idx = index,
            .sp_buf_ptr = (uintptr_t)buffer_at(ring, index)
        };
    }
    return &ring->slots[index];
}

int skywalk_ring_advance(channel_ring_t ring, channel_slot_t slot)
{
    uint32_t index;
    if (ring->error) {
        return ENXIO;
    }
    if (!index_of(ring, slot, &index)) {
        return EINVAL;
    }
    ring->cursor = next_index(ring, index);
    return 0;
}

int skywalk_ring_set(channel_ring_t ring, channel_slot_t slot, const slot_prop_t *properties)
{
    uint32_t index;
    if (ring->error) {
        return ENXIO;
    }
    if (!properties || properties->sp_len > ring->buffer_size ||
        !index_of(ring, slot, &index) || properties->sp_idx != index ||
        properties->sp_buf_ptr != (uintptr_t)buffer_at(ring, index)) {
        return EINVAL;
    }
    ring->slots[index].length = properties->sp_len;
    return 0;
}

static int sync_transmit(channel_ring_t ring, int fd)
{
    unsigned char version = SKYWALK_FRAME_VERSION;
    while (ring->begin != ring->cursor) {
        struct __slot_desc *slot = &ring->slots[ring->begin];
        struct iovec vectors[] = {
            { &version, sizeof(version) },
            { buffer_at(ring, ring->begin), slot->length }
        };
        struct msghdr message = { .msg_iov = vectors, .msg_iovlen = 2 };
        ssize_t sent = sendmsg(fd, &message, MSG_DONTWAIT | MSG_NOSIGNAL);
        if (sent < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK) {
                return 0;
            }
            return errno;
        }
        if ((size_t)sent != sizeof(version) + slot->length) {
            return EPROTO;
        }
        slot->length = 0;
        ring->begin = next_index(ring, ring->begin);
        ring->end = next_index(ring, ring->end);
    }
    return 0;
}

static int receive_pending(channel_ring_t ring, int fd)
{
    unsigned char version;
    /* Leave inspected records queued so select, poll and kqueue stay readable. */
    while (next_index(ring, ring->end) != ring->begin) {
        struct iovec vectors[] = {
            { &version, sizeof(version) },
            { buffer_at(ring, ring->end), ring->buffer_size }
        };
        struct msghdr message = { .msg_iov = vectors, .msg_iovlen = 2 };
        ssize_t size = recvmsg(fd, &message, MSG_DONTWAIT | MSG_PEEK);
        if (size < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK) {
                return 0;
            }
            return errno;
        }
        if (!size) {
            /* Preserve any unread slots after the final record. */
            return skywalk_ring_available(ring) ? 0 : ENXIO;
        }
        if (version != SKYWALK_FRAME_VERSION || (message.msg_flags & MSG_TRUNC) ||
            size - 1 > ring->buffer_size) {
            return EPROTO;
        }
        ring->slots[ring->end].length = (uint16_t)(size - 1);
        ring->end = next_index(ring, ring->end);
    }
    return 0;
}

static int sync_receive(channel_ring_t ring, int fd)
{
    unsigned char version;
    while (ring->begin != ring->cursor) {
        /*
         * Consuming one record decreases the socket's peek offset by the
         * full record length, even though we only read the protocol byte.
         */
        ssize_t consumed = recv(fd, &version, sizeof(version), MSG_DONTWAIT);
        if (consumed < 0) {
            return errno;
        }
        if (!consumed || version != SKYWALK_FRAME_VERSION) {
            return EPROTO;
        }
        ring->begin = next_index(ring, ring->begin);
    }
    return receive_pending(ring, fd);
}

static void record_error(channel_ring_t ring, int error)
{
    if (error == EPROTO || error == ENXIO || error == EPIPE || error == ECONNRESET) {
        ring->error = error;
    }
}

int skywalk_ring_sync(channel_ring_t ring, int fd)
{
    if (ring->error) {
        return ring->error;
    }
    int error = ring->transmit ? sync_transmit(ring, fd) : sync_receive(ring, fd);
    record_error(ring, error);
    return error;
}

void skywalk_ring_bind(channel_ring_t ring, int fd)
{
    ring->fd = fd;
}

void skywalk_ring_refresh(channel_ring_t ring)
{
    if (!ring->transmit && ring->fd >= 0 && !ring->error) {
        record_error(ring, receive_pending(ring, ring->fd));
    }
}
