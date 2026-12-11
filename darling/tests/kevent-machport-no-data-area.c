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

struct message {
    mach_msg_header_t header;
    unsigned char body[24];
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

static int check_no_area(qos_syscall submit, int kq, int pass_capacity)
{
    mach_port_t port;
    if (enqueue(submit, kq, &port, test_message_id) != 0)
        return 2;
    struct kevent_qos_s event = {0};
    _Alignas(mach_msg_header_t) unsigned char storage[512] = {0};
    size_t zero = 0;
    int count = submit(kq, NULL, 0, &event, 1, pass_capacity ? storage : NULL,
        pass_capacity ? &zero : NULL, 0);
    printf("capacity supplied=%d events=%d receive=%#x bytes=%llu residual=%zu\n",
        pass_capacity, count, event.fflags, (unsigned long long)event.ext[1], zero);
    if (count != 1 || event.ident != port || event.fflags != MACH_RCV_TOO_LARGE ||
        event.ext[1] != sizeof(struct message) || zero != 0)
        return 1;
    mach_msg_return_t retry = mach_msg((mach_msg_header_t *)storage, MACH_RCV_MSG | MACH_RCV_TIMEOUT,
        0, sizeof(storage), port, 1000, MACH_PORT_NULL);
    printf("retry=%#x\n", retry);
    return retry != MACH_MSG_SUCCESS || verify_message(storage, test_message_id);
}

int main(void)
{
    alarm(10);
    qos_syscall submit = (qos_syscall)dlsym(RTLD_DEFAULT, "kevent_qos");
    if (submit == NULL)
        return 2;
    int kq = kqueue();
    if (kq < 0)
        return 3;
    int no_area = check_no_area(submit, kq, 0);
    int zero_area = check_no_area(submit, kq, 1);
    close(kq);
    return no_area || zero_area;
}
