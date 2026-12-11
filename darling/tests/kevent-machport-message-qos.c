// Copyright (C) 2026 Lubos Dolezel
#define PRIVATE 1
#include <dlfcn.h>
#include <mach/mach.h>
#include <stdint.h>
#include <stdio.h>
#include <sys/event.h>
#include <unistd.h>

// XNU's kevent_qos record, which public simulator SDK headers omit.
struct kevent_qos_s {
    uint64_t ident;
    int16_t filter;
    uint16_t flags;
    int32_t qos;
    uint64_t udata;
    uint32_t fflags;
    uint32_t xflags;
    int64_t data;
    uint64_t ext[4];
};

typedef int (*qos_syscall)(int, const struct kevent_qos_s *, int,
    struct kevent_qos_s *, int, void *, size_t *, unsigned int);

int main(void)
{
    alarm(10);
    qos_syscall kevent_qos = (qos_syscall)dlsym(RTLD_DEFAULT, "kevent_qos");
    if (kevent_qos == NULL)
        return 2;
    mach_port_t port;
    if (mach_port_allocate(mach_task_self(), MACH_PORT_RIGHT_RECEIVE, &port) != KERN_SUCCESS ||
        mach_port_insert_right(mach_task_self(), port, port, MACH_MSG_TYPE_MAKE_SEND) != KERN_SUCCESS)
        return 3;
    int kq = kqueue();
    if (kq < 0)
        return 4;
    _Alignas(mach_msg_header_t) unsigned char storage[256];
    struct kevent_qos_s change = {
        .ident = port,
        .filter = EVFILT_MACHPORT,
        .flags = EV_ADD | EV_DISPATCH,
        .fflags = MACH_RCV_MSG,
        .ext = { (uintptr_t)storage, sizeof(storage) },
    };
    if (kevent_qos(kq, &change, 1, NULL, 0, NULL, NULL, 0) != 0)
        return 5;

    mach_msg_header_t message = {
        .msgh_bits = MACH_MSGH_BITS(MACH_MSG_TYPE_COPY_SEND, 0),
        .msgh_size = sizeof(message),
        .msgh_remote_port = port,
        .msgh_id = 43280,
    };
    // XNU's mach_msg_priority_encode encodes utility QoS (3), a
    // user-initiated override (5), and a relative priority of zero.
    const uint32_t send_priority = (3u << 16) | (5u << 20) | (255u << 8);
    if (mach_msg(&message, MACH_SEND_MSG | MACH_SEND_OVERRIDE, sizeof(message),
        0, MACH_PORT_NULL, MACH_MSG_TIMEOUT_NONE, send_priority) != MACH_MSG_SUCCESS)
        return 6;

    struct kevent_qos_s event = { .ext = { 0, 0, UINT64_MAX, UINT64_MAX } };
    const unsigned int immediate = 1;
    int count = kevent_qos(kq, NULL, 0, &event, 1, NULL, NULL, 0);
    printf("count=%d filter=%d receive=%#x message_priority=%#llx\n",
        count, event.filter, event.fflags, (unsigned long long)event.ext[2]);
    // The receive returns two pthread priority encodings in ext[2].
    const uint64_t expected = ((uint64_t)0x4ff << 32) | 0x10ff;
    if (count != 1 || event.filter != EVFILT_MACHPORT || event.fflags != MACH_MSG_SUCCESS ||
        event.ext[0] != (uintptr_t)storage || event.ext[2] != expected || event.ext[3] != 0)
        return 1;

    change.ident = 43280;
    change.filter = EVFILT_USER;
    change.flags = EV_ADD | EV_RECEIPT;
    change.fflags = 0;
    event.ext[2] = UINT64_MAX;
    count = kevent_qos(kq, &change, 1, &event, 1, NULL, NULL, immediate);
    close(kq);
    return count != 1 || !(event.flags & EV_ERROR) || event.data != 0 || event.ext[2] != 0;
}
