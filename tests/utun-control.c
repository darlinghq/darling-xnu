/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (C) 2026 Lubos Dolezel */
#include <arpa/inet.h>
#include <errno.h>
#include <net/if_utun.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <sys/ioctl.h>
#include <sys/kern_control.h>
#include <sys/socket.h>
#include <sys/sys_domain.h>
#include <sys/wait.h>
#include <unistd.h>

#include "../libsyscall/wrappers/skywalk/channel.h"

static void check(int success, const char* message)
{
    if (!success) {
        fprintf(stderr, "%s (errno=%d)\n", message, errno);
        exit(1);
    }
}

static void exchange(uint8_t *left, uint8_t *right, size_t count)
{
    for (size_t i = 0; i < count; ++i) {
        uint8_t byte = left[i];
        left[i] = right[i];
        right[i] = byte;
    }
}

static void answer_udp(int fd, channel_t channel, uint32_t expected_family)
{
    struct pollfd read = {fd, POLLIN, 0};
    uint8_t bytes[2048];
    ssize_t length;
    uint8_t *packet = bytes + sizeof(uint32_t);
    size_t ip_length = expected_family == AF_INET6 ? 40 : 20;
    channel_ring_t rx = channel ? os_channel_rx_ring(channel, os_channel_ring_id(channel, CHANNEL_FIRST_RX_RING)) : NULL;
    channel_ring_t tx = channel ? os_channel_tx_ring(channel, os_channel_ring_id(channel, CHANNEL_FIRST_TX_RING)) : NULL;
    if (channel)
        check(rx && tx, "look up both channel rings");
    for (;;) {
        check(poll(&read, 1, 15000) == 1 && (read.revents & POLLIN), "wait for TUN packet");
        if (channel) {
            slot_prop_t slot = {0};
            channel_slot_t position = os_channel_get_next_slot(rx, NULL, &slot);
            check(position && slot.sp_len <= sizeof bytes, "read the pollable receive ring");
            length = slot.sp_len;
            memcpy(bytes, (void *)(uintptr_t)slot.sp_buf_ptr, length);
            check(os_channel_advance_slot(rx, position) == 0 && os_channel_sync(channel, CHANNEL_SYNC_RX) == 0,
                "consume the frame through RX synchronization");
        } else {
            length = recv(fd, bytes, sizeof bytes, 0);
        }
        check(length > 0, "receive Darwin-framed packet");
        if (length < (ssize_t)(sizeof(uint32_t) + ip_length + 8))
            continue;
        uint32_t family;
        memcpy(&family, bytes, sizeof family);
        if (ntohl(family) == expected_family && packet[expected_family == AF_INET6 ? 6 : 9] == IPPROTO_UDP)
            break;
    }

    // Swapping addresses and UDP ports keeps the checksums unchanged.
    if (expected_family == AF_INET6)
        exchange(packet + 8, packet + 24, 16);
    else
        exchange(packet + 12, packet + 16, 4);
    exchange(packet + ip_length, packet + ip_length + 2, 2);
    if (channel) {
        slot_prop_t slot = {0};
        channel_slot_t position = os_channel_get_next_slot(tx, NULL, &slot);
        check(position && slot.sp_len >= length, "allocate a transmit slot");
        memcpy((void *)(uintptr_t)slot.sp_buf_ptr, bytes, length);
        slot.sp_len = length;
        os_channel_set_slot_properties(tx, position, &slot);
        check(os_channel_advance_slot(tx, position) == 0 && os_channel_sync(channel, CHANNEL_SYNC_TX) == 0,
            "return UDP packet through TX synchronization");
    } else {
        check(send(fd, bytes, length, 0) == length, "return UDP packet to TUN");
    }
}

static void test_channel_options(int fd)
{
    socklen_t length;
    uint8_t id[16];
    int enabled;
    length = sizeof enabled;
    check(getsockopt(fd, SYSPROTO_CONTROL, UTUN_OPT_ENABLE_CHANNEL, &enabled, &length) == 0 && enabled == 0,
        "channels are initially disabled");
    length = sizeof id;
    check(getsockopt(fd, SYSPROTO_CONTROL, UTUN_OPT_GET_CHANNEL_UUID, id, &length) == -1 && errno == ENXIO,
        "a disabled channel has no UUID");
    enabled = 1;
    check(setsockopt(fd, SYSPROTO_CONTROL, UTUN_OPT_ENABLE_CHANNEL, &enabled, 1) == -1 && errno == EMSGSIZE,
        "enable requires a whole integer");
    check(setsockopt(fd, SYSPROTO_CONTROL, UTUN_OPT_ENABLE_CHANNEL, &enabled, sizeof enabled) == 0,
        "enable the channel as an authorized process");
    length = sizeof enabled;
    check(getsockopt(fd, SYSPROTO_CONTROL, UTUN_OPT_ENABLE_CHANNEL, &enabled, &length) == 0 && enabled == 1,
        "observe the enabled channel");
    length = 1;
    check(getsockopt(fd, SYSPROTO_CONTROL, UTUN_OPT_GET_CHANNEL_UUID, id, &length) == -1 && errno == EMSGSIZE,
        "UUID requires all sixteen bytes");
    length = sizeof id;
    check(getsockopt(fd, SYSPROTO_CONTROL, UTUN_OPT_GET_CHANNEL_UUID, id, &length) == 0 &&
        (id[6] & 0xf0) == 0x40 && (id[8] & 0xc0) == 0x80,
        "read the registered channel UUID");
    check(setsockopt(fd, SYSPROTO_CONTROL, UTUN_OPT_ENABLE_CHANNEL, &enabled, sizeof enabled) == -1 && errno == EEXIST,
        "an enabled channel cannot be registered twice");
    enabled = 0;
    check(setsockopt(fd, SYSPROTO_CONTROL, UTUN_OPT_ENABLE_CHANNEL, &enabled, sizeof enabled) == 0,
        "disable and revoke the channel");
    length = sizeof id;
    check(getsockopt(fd, SYSPROTO_CONTROL, UTUN_OPT_GET_CHANNEL_UUID, id, &length) == -1 && errno == ENXIO,
        "the revoked UUID is unavailable");
    puts("UTUN channel options changed and reported real daemon state");

}

int main(int argc, char **argv)
{
    check(argc == 2, "expected denied, packets or rings argument");
    int fd = socket(AF_SYSTEM, SOCK_DGRAM, SYSPROTO_CONTROL);
    check(fd >= 0, "open kernel control socket");

    int socket_type = 0;
    socklen_t length = sizeof socket_type;
    check(getsockopt(fd, SOL_SOCKET, SO_TYPE, &socket_type, &length) == 0 &&
        socket_type == SOCK_DGRAM, "control socket reports datagram type");

    struct ctl_info controller = {0};
    strlcpy(controller.ctl_name, "com.example.nonexistent", sizeof controller.ctl_name);
    check(ioctl(fd, CTLIOCGINFO, &controller) == -1 && errno == ENOENT, "reject unknown control");
    strlcpy(controller.ctl_name, UTUN_CONTROL_NAME, sizeof controller.ctl_name);
    check(ioctl(fd, CTLIOCGINFO, &controller) == 0 && controller.ctl_id != 0, "discover UTUN");

    uint8_t id[16];
    length = sizeof id;
    check(getsockopt(fd, SYSPROTO_CONTROL, UTUN_OPT_GET_CHANNEL_UUID, id, &length) == -1 && errno == EINVAL,
        "an unconnected control has no channel UUID");

    int enabled = 1;
    check(setsockopt(fd, SYSPROTO_CONTROL, UTUN_OPT_ENABLE_CHANNEL, &enabled, sizeof enabled) == -1 && errno == EINVAL,
        "an unconnected control cannot enable a channel");

    struct sockaddr_ctl address = {0};
    address.sc_len = sizeof address;
    address.sc_family = AF_SYSTEM;
    address.ss_sysaddr = AF_SYS_CONTROL;
    address.sc_id = controller.ctl_id;
    int result = connect(fd, (const struct sockaddr *)&address, sizeof address);
    if (strcmp(argv[1], "denied") == 0) {
        check(result == -1 && errno == EPERM, "UTUN requires network authority");
        close(fd);
        puts("UTUN discovery and privilege check passed");
        return 0;
    }

    int rings = strcmp(argv[1], "rings") == 0;
    check(rings || strcmp(argv[1], "packets") == 0, "unknown test mode");
    check(result == 0, "connect UTUN in private namespace");
    test_channel_options(fd);
    check(connect(fd, (const struct sockaddr *)&address, sizeof address) == -1 && errno == EISCONN,
        "a descriptor can connect only once");

    char name[16];
    length = sizeof name;
    check(getsockopt(fd, SYSPROTO_CONTROL, UTUN_OPT_IFNAME, name, &length) == 0 &&
        length > 4 && length <= sizeof name && name[length - 1] == '\0' &&
        strncmp(name, "utun", 4) == 0, "read the actual interface name");

    channel_t channel = NULL;
    int packet_fd = fd;
    if (rings) {
        enabled = 1;
        check(setsockopt(fd, SYSPROTO_CONTROL, UTUN_OPT_ENABLE_CHANNEL, &enabled, sizeof enabled) == 0,
            "enable the channel for packet traffic");
        length = sizeof id;
        check(getsockopt(fd, SYSPROTO_CONTROL, UTUN_OPT_GET_CHANNEL_UUID, id, &length) == 0,
            "get the packet channel UUID");
        pid_t child = fork();
        check(child >= 0, "fork a separate channel client");
        if (child == 0) {
            channel_t foreign = os_channel_create(id, 0);
            _exit(!foreign && errno == EACCES ? 0 : 1);
        }
        int child_status = 0;
        check(waitpid(child, &child_status, 0) == child && WIFEXITED(child_status) &&
            WEXITSTATUS(child_status) == 0, "a different process cannot open the inherited channel UUID");
        channel_attr_t attributes = os_channel_attr_create();
        check(attributes != NULL, "allocate the attributes object");
        channel = os_channel_create_extended(id, 0, CHANNEL_DIR_TX_RX, CHANNEL_RING_ID_ANY, attributes);
        check(channel != NULL, "open a real channel to the registered kernel pipe");
        uint64_t slot_size = 0;
        check(os_channel_read_attr(channel, attributes) == 0 &&
            os_channel_attr_get(attributes, CHANNEL_ATTR_SLOT_BUF_SIZE, &slot_size) == 0 && slot_size == 2048,
            "read provider attributes through the channel");
        os_channel_attr_destroy(attributes);
        packet_fd = os_channel_get_fd(channel);
        check(packet_fd >= 0 && packet_fd != fd && (fcntl(packet_fd, F_GETFD) & FD_CLOEXEC),
            "get a separate, close-on-exec channel descriptor");
    }

    // The test runner waits for this line before configuring the isolated interface.
    printf("%s\n", name);
    fflush(stdout);
    answer_udp(packet_fd, channel, AF_INET);
    answer_udp(packet_fd, channel, AF_INET6);
    close(fd);
    if (channel) {
        struct pollfd hangup = {packet_fd, 0, 0};
        check(poll(&hangup, 1, 5000) == 1 && os_channel_is_defunct(channel),
            "closing the control socket revokes the channel");
        os_channel_destroy(channel);
        check(os_channel_create(id, 0) == NULL && errno == ENOENT, "the revoked UUID cannot reopen");
    }
    puts("UTUN returned both IPv4 and IPv6 packets");
    return 0;
}
