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

enum { immediate = 1, error_events = 2, workq = 0x20, workloop = 0x400 };
static const uint64_t loop_id = 0x900018500ULL;
static const mach_msg_id_t first_id = 43001;

typedef int (*workq_init)(void (*)(unsigned long), void (*)(void **, int *),
    void (*)(uint64_t *, void **, int *), int, int);
typedef int (*workloop_syscall)(uint64_t, const struct kevent_qos_s *, int,
    struct kevent_qos_s *, int, void *, size_t *, unsigned int);

struct message {
    mach_msg_header_t header;
    unsigned char body[128];
};

static mach_port_t ports[3];
static atomic_uint ready;
static atomic_uint done;
static atomic_uint valid;
static atomic_uint failures;

static int valid_message(const struct kevent_qos_s *event, unsigned int index)
{
    if (event->fflags != MACH_MSG_SUCCESS || !event->ext[0] ||
        event->ext[1] < sizeof(struct message))
        return 0;
    struct message message;
    memcpy(&message, (const void *)(uintptr_t)event->ext[0], sizeof(message));
    return message.header.msgh_id == first_id + (mach_msg_id_t)index &&
        message.body[0] == 0x51 + index && message.body[127] == 0x51 + index;
}

static void record(const struct kevent_qos_s *events, int count, unsigned int begin, unsigned int end)
{
    for (int i = 0; i < count; ++i) {
        const struct kevent_qos_s *event = &events[i];
        unsigned int index = begin;
        while (index < end && event->ident != ports[index])
            ++index;
        if (index == end || event->filter != EVFILT_MACHPORT || !valid_message(event, index)) {
            fprintf(stderr, "worker rejected event filter=%d port=%llu receive=%#x bytes=%llu\n",
                event->filter, (unsigned long long)event->ident, event->fflags,
                (unsigned long long)event->ext[1]);
            atomic_fetch_add(&failures, 1);
            continue;
        }

        // Keep the first receive live while a second scan fills another area.
        if (index == 0) {
            atomic_fetch_or(&ready, 1u);
            for (unsigned int attempt = 0; attempt < 400 && !(atomic_load(&done) & 2u); ++attempt)
                usleep(10000);
            if (!(atomic_load(&done) & 2u) || !valid_message(event, index)) {
                atomic_fetch_add(&failures, 1);
                continue;
            }
        }
        atomic_fetch_or(&valid, 1u << index);
        atomic_fetch_or(&done, 1u << index);
    }
}

static void worker(unsigned long priority)
{
    (void)priority;
}

static void kevent_worker(void **events, int *count)
{
    record(*events, *count, 0, 2);
    *count = 0;
}

static void workloop_worker(uint64_t *id, void **events, int *count)
{
    if (*id == loop_id)
        record(*events, *count, 2, 3);
    else
        atomic_fetch_add(&failures, 1);
    *count = 0;
}

static int send_message(unsigned int index)
{
    struct message message = {
        .header = {
            .msgh_bits = MACH_MSGH_BITS(MACH_MSG_TYPE_COPY_SEND, 0),
            .msgh_size = sizeof(message),
            .msgh_remote_port = ports[index],
            .msgh_id = first_id + (mach_msg_id_t)index,
        },
    };
    memset(message.body, 0x51 + index, sizeof(message.body));
    return mach_msg(&message.header, MACH_SEND_MSG, sizeof(message), 0,
        MACH_PORT_NULL, MACH_MSG_TIMEOUT_NONE, MACH_PORT_NULL) != MACH_MSG_SUCCESS;
}

int main(void)
{
    alarm(12);
    workq_init init = (workq_init)dlsym(RTLD_DEFAULT, "_pthread_workqueue_init_with_workloop");
    qos_syscall kevent_qos = (qos_syscall)dlsym(RTLD_DEFAULT, "kevent_qos");
    workloop_syscall kevent_id = (workloop_syscall)dlsym(RTLD_DEFAULT, "kevent_id");
    if (!init || !kevent_qos || !kevent_id || init(worker, kevent_worker, workloop_worker, 0, 0))
        return 2;

    for (unsigned int index = 0; index < 3; ++index) {
        if (mach_port_allocate(mach_task_self(), MACH_PORT_RIGHT_RECEIVE, &ports[index]) != KERN_SUCCESS ||
            mach_port_insert_right(mach_task_self(), ports[index], ports[index],
                MACH_MSG_TYPE_MAKE_SEND) != KERN_SUCCESS)
            return 3;
        struct kevent_qos_s change = {
            .ident = ports[index],
            .filter = EVFILT_MACHPORT,
            .flags = EV_ADD | EV_ONESHOT,
            .qos = index == 0 ? 0x4ff : 0x10ff,
            .fflags = MACH_RCV_MSG | MACH_RCV_LARGE | MACH_RCV_LARGE_IDENTITY,
        };
        int status = index == 2 ?
            kevent_id(loop_id, &change, 1, NULL, 0, NULL, NULL, workloop | immediate | error_events) :
            kevent_qos(-1, &change, 1, NULL, 0, NULL, NULL, workq | immediate | error_events);
        if (status != 0) {
            perror("register Mach event");
            return 4;
        }
    }

    if (send_message(0) != 0)
        return 5;
    for (unsigned int i = 0; i < 200 && !atomic_load(&ready) && !atomic_load(&failures); ++i)
        usleep(10000);
    if (!atomic_load(&ready) || send_message(1) != 0 || send_message(2) != 0) {
        printf("first worker ready=%u failures=%u\n", atomic_load(&ready), atomic_load(&failures));
        return 1;
    }
    for (unsigned int i = 0; i < 300 && atomic_load(&done) != 7 && !atomic_load(&failures); ++i)
        usleep(10000);
    printf("worker payloads=%u done=%u failures=%u\n",
        atomic_load(&valid), atomic_load(&done), atomic_load(&failures));
    return atomic_load(&done) != 7 || atomic_load(&valid) != 7 || atomic_load(&failures) != 0;
}
