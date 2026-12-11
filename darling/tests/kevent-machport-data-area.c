// Copyright (C) 2026 Lubos Dolezel
#define PRIVATE 1
#include <dlfcn.h>
#include <mach/mach.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/event.h>
#include <unistd.h>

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

static const unsigned int test_message_id = 43291;
// XNU's private kevent flags are omitted from public SDK headers.
enum { stack_data = 0x8 };

struct message {
    mach_msg_header_t header;
    unsigned char body[128];
};

static int enqueue(qos_syscall kevent_qos, int kq, mach_port_t *port, unsigned int id)
{
    if (mach_port_allocate(mach_task_self(), MACH_PORT_RIGHT_RECEIVE, port) != KERN_SUCCESS ||
        mach_port_insert_right(mach_task_self(), *port, *port, MACH_MSG_TYPE_MAKE_SEND) != KERN_SUCCESS)
        return 1;
    struct kevent_qos_s change = {
        .ident = *port,
        .filter = EVFILT_MACHPORT,
        .flags = EV_ADD | EV_ONESHOT,
        .fflags = MACH_RCV_MSG | MACH_RCV_LARGE | MACH_RCV_LARGE_IDENTITY,
    };
    if (kevent_qos(kq, &change, 1, NULL, 0, NULL, NULL, 0) != 0)
        return 2;
    struct message message = {
        .header = {
            .msgh_bits = MACH_MSGH_BITS(MACH_MSG_TYPE_COPY_SEND, 0),
            .msgh_size = sizeof(message),
            .msgh_remote_port = *port,
            .msgh_id = id,
        },
    };
    memset(message.body, 0x5a, sizeof(message.body));
    return mach_msg(&message.header, MACH_SEND_MSG, sizeof(message), 0,
        MACH_PORT_NULL, MACH_MSG_TIMEOUT_NONE, MACH_PORT_NULL) != MACH_MSG_SUCCESS;
}

static int verify_message(const void *storage, unsigned int id)
{
    struct message message;
    memcpy(&message, storage, sizeof(message));
    if (message.header.msgh_id != (mach_msg_id_t)id)
        return 1;
    for (size_t i = 0; i < sizeof(message.body); ++i) {
        if (message.body[i] != 0x5a)
            return 1;
    }
    return 0;
}

static int check_area(qos_syscall kevent_qos, unsigned int flags)
{
    int kq = kqueue();
    if (kq < 0)
        return 3;
    mach_port_t ports[2];
    for (size_t i = 0; i < 2; ++i) {
        if (enqueue(kevent_qos, kq, &ports[i], test_message_id + i) != 0)
            return 4;
    }

    _Alignas(mach_msg_header_t) unsigned char storage[512] = {0};
    size_t remaining = sizeof(storage);
    struct kevent_qos_s events[2] = {0};
    size_t seen = 0;
    size_t used = 0;
    while (seen != 3) {
        // A second socket notification may reach epoll after the first one.
        size_t available = sizeof(storage) - used;
        remaining = available;
        void *base = flags & stack_data ? storage : storage + used;
        int count = kevent_qos(kq, NULL, 0, events, 2, base, &remaining, flags);
        if (count < 1)
            return 5;
        size_t before = used;
        for (int i = 0; i < count; ++i) {
            const struct kevent_qos_s *event = &events[i];
            unsigned int index = event->ident == ports[1];
            printf("flags=%#x port=%llu receive=%#x bytes=%llu\n", flags,
                (unsigned long long)event->ident, event->fflags, (unsigned long long)event->ext[1]);
            if (event->ident != ports[index] || (seen & (1u << index)) ||
                event->fflags != MACH_MSG_SUCCESS ||
                event->ext[1] < sizeof(struct message) || event->ext[1] > sizeof(storage) - used)
                return 1;
            size_t offset = flags & stack_data ? sizeof(storage) - used - event->ext[1] : used;
            if (event->ext[0] != (uintptr_t)(storage + offset) ||
                verify_message(storage + offset, test_message_id + index))
                return 1;
            used += event->ext[1];
            seen |= 1u << index;
        }
        if (remaining != available - (used - before))
            return 1;
    }
    printf("two messages bytes=%zu residual=%zu\n", used, sizeof(storage) - used);

    mach_port_t retry_port;
    if (enqueue(kevent_qos, kq, &retry_port, test_message_id + 2) != 0)
        return 6;
    size_t short_size = sizeof(mach_msg_header_t);
    remaining = short_size;
    int count = kevent_qos(kq, NULL, 0, events, 1, storage, &remaining, flags);
    printf("short area count=%d receive=%#x residual=%zu\n", count, events[0].fflags, remaining);
    if (count != 1 || events[0].ident != retry_port || events[0].fflags != MACH_RCV_TOO_LARGE ||
        events[0].ext[1] != sizeof(struct message) || remaining != short_size)
        return 1;

    mach_msg_return_t retry = mach_msg((mach_msg_header_t *)storage, MACH_RCV_MSG | MACH_RCV_TIMEOUT,
        0, sizeof(storage), retry_port, 1000, MACH_PORT_NULL);
    printf("direct retry return=%#x\n", retry);
    close(kq);
    return retry != MACH_MSG_SUCCESS || verify_message(storage, test_message_id + 2);
}

int main(void)
{
    alarm(10);
    qos_syscall kevent_qos = (qos_syscall)dlsym(RTLD_DEFAULT, "kevent_qos");
    if (kevent_qos == NULL)
        return 2;
    int result = check_area(kevent_qos, 0);
    if (result != 0)
        return result;
    return check_area(kevent_qos, stack_data);
}
