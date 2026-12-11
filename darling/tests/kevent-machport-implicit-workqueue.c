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

#include <stdatomic.h>

enum { workq = 0x20 };
static const mach_msg_id_t first_id = 43001;

typedef int (*workq_init)(void (*)(unsigned long), void (*)(void **, int *),
    void (*)(uint64_t *, void **, int *), int, int);

struct message {
    mach_msg_header_t header;
    unsigned char body[128];
};

static mach_port_t port;
static atomic_uint valid;
static atomic_uint delivered;

static int valid_message(const struct kevent_qos_s *event)
{
    if (event->fflags != MACH_MSG_SUCCESS || !event->ext[0] ||
        event->ext[1] < sizeof(struct message))
        return 0;
    struct message message;
    memcpy(&message, (const void *)(uintptr_t)event->ext[0], sizeof(message));
    return message.header.msgh_id == first_id &&
        message.body[0] == 0x51 && message.body[127] == 0x51;
}

static void worker(unsigned long priority)
{
    (void)priority;
}

static void kevent_worker(void **events, int *count)
{
    const struct kevent_qos_s *event = *events;
    printf("worker events=%d receive=%#x bytes=%llu\n", *count, event->fflags,
        (unsigned long long)event->ext[1]);
    if (*count == 1 && event->ident == port && event->filter == EVFILT_MACHPORT &&
        valid_message(event))
        atomic_store(&valid, 1);
    atomic_store(&delivered, 1);
    *count = 0;
}

static void workloop_worker(uint64_t *id, void **events, int *count)
{
    (void)id;
    (void)events;
    *count = 0;
}

int main(void)
{
    alarm(10);
    workq_init init = (workq_init)dlsym(RTLD_DEFAULT, "_pthread_workqueue_init_with_workloop");
    qos_syscall kevent_qos = (qos_syscall)dlsym(RTLD_DEFAULT, "kevent_qos");
    if (!init || !kevent_qos || init(worker, kevent_worker, workloop_worker, 0, 0))
        return 2;
    if (mach_port_allocate(mach_task_self(), MACH_PORT_RIGHT_RECEIVE, &port) != KERN_SUCCESS ||
        mach_port_insert_right(mach_task_self(), port, port,
            MACH_MSG_TYPE_MAKE_SEND) != KERN_SUCCESS)
        return 3;
    struct message message = {
        .header = {
            .msgh_bits = MACH_MSGH_BITS(MACH_MSG_TYPE_COPY_SEND, 0),
            .msgh_size = sizeof(message),
            .msgh_remote_port = port,
            .msgh_id = first_id
        },
    };
    memset(message.body, 0x51, sizeof(message.body));
    if (mach_msg(&message.header, MACH_SEND_MSG, sizeof(message), 0,
        MACH_PORT_NULL, MACH_MSG_TIMEOUT_NONE, MACH_PORT_NULL) != MACH_MSG_SUCCESS)
        return 4;
    struct kevent_qos_s change = {
        .ident = port,
        .filter = EVFILT_MACHPORT,
        .flags = EV_ADD | EV_ONESHOT,
        .qos = 0x4ff,
        .fflags = MACH_RCV_MSG | MACH_RCV_LARGE | MACH_RCV_LARGE_IDENTITY,
    };
    int result = kevent_qos(-1, &change, 1, NULL, 0, NULL, NULL, workq);
    for (unsigned int attempt = 0; attempt < 100 && !atomic_load(&delivered); ++attempt)
        usleep(10000);
    printf("submit=%d delivered=%u valid=%u\n", result, atomic_load(&delivered), atomic_load(&valid));
    return result != 0 || !atomic_load(&delivered) || !atomic_load(&valid);
}
