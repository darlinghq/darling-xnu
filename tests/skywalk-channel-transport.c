/* SPDX-License-Identifier: GPL-3.0-only */

#include "../libsyscall/wrappers/skywalk/channel_ring.h"

#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

#ifdef __APPLE__
#include <dlfcn.h>
#include <sys/event.h>
#endif

static int prepare(int pair[2])
{
    int offset = 0;
    assert(socketpair(AF_UNIX, SOCK_SEQPACKET, 0, pair) == 0);
    assert(fcntl(pair[0], F_SETFD, FD_CLOEXEC) == 0);
    assert(fcntl(pair[1], F_SETFD, FD_CLOEXEC) == 0);
#ifdef __APPLE__
    /* This fixture sets the Linux socket option a provider will set before handoff. */
    int (*linux_syscall)(int, long, long, long, long, long, long) =
        dlsym(RTLD_DEFAULT, "__linux_syscall");
    assert(linux_syscall);
#if defined(__i386__)
    long args[] = {pair[1], 1, 42, (long)&offset, sizeof(offset)};
    return linux_syscall(102, 14, (long)args, 0, 0, 0, 0);
#elif defined(__x86_64__)
    return linux_syscall(54, pair[1], 1, 42, (long)&offset, sizeof(offset), 0);
#else
#error The guest fixture supports i386 and x86_64
#endif
#else
    return setsockopt(pair[1], SOL_SOCKET, SO_PEEK_OFF, &offset, sizeof(offset));
#endif
}

static int readable(int fd, int timeout)
{
    struct pollfd descriptor = { .fd = fd, .events = POLLIN };
    assert(poll(&descriptor, 1, timeout) >= 0);
    return descriptor.revents & POLLIN;
}

static channel_slot_t enqueue(channel_ring_t ring, channel_slot_t previous, uint32_t value, uint16_t length)
{
    slot_prop_t prop;
    channel_slot_t slot = skywalk_ring_next(ring, previous, &prop);
    assert(slot && prop.sp_len >= length && prop.sp_buf_ptr % 8 == 0);
    memcpy((void *)(uintptr_t)prop.sp_buf_ptr, &value, length);
    prop.sp_len = length;
    assert(skywalk_ring_set(ring, slot, &prop) == 0);
    return slot;
}

static channel_slot_t inspect(channel_ring_t ring, channel_slot_t previous, uint32_t value, uint16_t length)
{
    slot_prop_t prop;
    channel_slot_t slot = skywalk_ring_next(ring, previous, &prop);
    assert(slot && prop.sp_len == length);
    assert(memcmp((const void *)(uintptr_t)prop.sp_buf_ptr, &value, length) == 0);
    return slot;
}

#ifdef __APPLE__
static int kqueue_readable(int queue)
{
    struct kevent event;
    struct timespec timeout = {0, 0};
    int result = kevent(queue, NULL, 0, &event, 1, &timeout);
    assert(result >= 0);
    return result;
}
#endif

static void test_poll_and_wrap(void)
{
    int pair[2];
    assert(prepare(pair) == 0);
    channel_ring_t tx = skywalk_ring_create(3, 5, true);
    channel_ring_t rx = skywalk_ring_create(2, 5, false);
    assert(tx && rx);
#ifdef __APPLE__
    int queue = kqueue();
    assert(queue >= 0);
    struct kevent watch;
    EV_SET(&watch, pair[1], EVFILT_READ, EV_ADD, 0, 0, NULL);
    assert(kevent(queue, &watch, 1, NULL, 0, NULL) == 0);
#endif
    for (uint32_t iteration = 0; iteration < 1024; ++iteration) {
        uint32_t value = iteration * 3;
        assert(skywalk_ring_available(tx) == 3);
        assert(skywalk_ring_available(rx) == 0);
        assert(!readable(pair[1], 0));
        channel_slot_t first = enqueue(tx, NULL, value, sizeof(value));
        channel_slot_t second = enqueue(tx, first, 0, 0);
        channel_slot_t third = enqueue(tx, second, value + 2, sizeof(value));
        assert(skywalk_ring_next(tx, third, NULL) == NULL);
        assert(skywalk_ring_advance(rx, first) == EINVAL);
        assert(skywalk_ring_advance(tx, third) == 0);
        assert(skywalk_ring_advance(tx, first) == EINVAL);
        assert(skywalk_ring_available(tx) == 0);
        assert(!readable(pair[1], 0));
        assert(skywalk_ring_sync(tx, pair[0]) == 0);
        assert(readable(pair[1], 0));

        assert(skywalk_ring_sync(rx, pair[1]) == 0);
        assert(readable(pair[1], 0));
#ifdef __APPLE__
        assert(kqueue_readable(queue));
#endif
        assert(skywalk_ring_available(rx) == 2);
        first = inspect(rx, NULL, value, sizeof(value));
        assert(inspect(rx, NULL, value, sizeof(value)) == first);
        second = inspect(rx, first, 0, 0);
        assert(skywalk_ring_next(rx, second, NULL) == NULL);
        assert(skywalk_ring_advance(rx, first) == 0);
        assert(readable(pair[1], 0));
        assert(skywalk_ring_sync(rx, pair[1]) == 0);

        second = inspect(rx, NULL, 0, 0);
        third = inspect(rx, second, value + 2, sizeof(value));
        assert(skywalk_ring_advance(rx, third) == 0);
        assert(readable(pair[1], 0));
        assert(skywalk_ring_sync(rx, pair[1]) == 0);
        assert(!readable(pair[1], 0));
#ifdef __APPLE__
        assert(!kqueue_readable(queue));
#endif
    }
#ifdef __APPLE__
    close(queue);
#endif
    close(pair[0]);
    assert(skywalk_ring_sync(rx, pair[1]) == ENXIO);
    assert(skywalk_ring_sync(tx, pair[1]) == 0);
    channel_slot_t slot = enqueue(tx, NULL, 1, 4);
    assert(skywalk_ring_advance(tx, slot) == 0);
    assert(skywalk_ring_sync(tx, pair[1]) == EPIPE);
    assert(skywalk_ring_advance(tx, slot) == ENXIO);
    close(pair[1]);
    skywalk_ring_destroy(tx);
    skywalk_ring_destroy(rx);
}

static void test_cross_process(void)
{
    int pair[2];
    assert(prepare(pair) == 0);
    pid_t child = fork();
    assert(child >= 0);
    if (!child) {
        close(pair[1]);
        channel_ring_t tx = skywalk_ring_create(17, 7, true);
        assert(tx);
        for (uint32_t value = 0; value < 10000; ++value) {
            while (!skywalk_ring_available(tx)) {
                struct pollfd descriptor = { .fd = pair[0], .events = POLLOUT };
                assert(poll(&descriptor, 1, 3000) == 1);
                assert(skywalk_ring_sync(tx, pair[0]) == 0);
            }
            channel_slot_t slot = enqueue(tx, NULL, value, sizeof(value));
            assert(skywalk_ring_advance(tx, slot) == 0);
            assert(skywalk_ring_sync(tx, pair[0]) == 0);
        }
        while (skywalk_ring_available(tx) < 17) {
            struct pollfd descriptor = { .fd = pair[0], .events = POLLOUT };
            assert(poll(&descriptor, 1, 3000) == 1);
            assert(skywalk_ring_sync(tx, pair[0]) == 0);
        }
        skywalk_ring_destroy(tx);
        close(pair[0]);
        _exit(0);
    }
    close(pair[0]);
    channel_ring_t rx = skywalk_ring_create(13, 7, false);
    assert(rx);
    for (uint32_t value = 0; value < 10000; ++value) {
        while (!skywalk_ring_available(rx)) {
            assert(readable(pair[1], 3000));
            assert(skywalk_ring_sync(rx, pair[1]) == 0);
        }
        channel_slot_t slot = inspect(rx, NULL, value, sizeof(value));
        assert(skywalk_ring_advance(rx, slot) == 0);
    }
    int result = skywalk_ring_sync(rx, pair[1]);
    assert(result == 0 || result == ENXIO);
    int status;
    assert(waitpid(child, &status, 0) == child && WIFEXITED(status) && WEXITSTATUS(status) == 0);
    assert(skywalk_ring_sync(rx, pair[1]) == ENXIO);
    skywalk_ring_destroy(rx);
    close(pair[1]);
}

static void test_bad_frame(void)
{
    int pair[2];
    assert(prepare(pair) == 0);
    channel_ring_t rx = skywalk_ring_create(2, 4, false);
    assert(rx);
    const unsigned char oversized[] = {1, 2, 3, 4, 5, 6};
    assert(send(pair[0], oversized, sizeof(oversized), 0) == sizeof(oversized));
    assert(skywalk_ring_sync(rx, pair[1]) == EPROTO);
    assert(skywalk_ring_sync(rx, pair[1]) == EPROTO);
    assert(skywalk_ring_next(rx, NULL, NULL) == NULL);
    skywalk_ring_destroy(rx);
    close(pair[0]);
    close(pair[1]);
}

int main(void)
{
    _Static_assert(sizeof(slot_prop_t) == 64, "Darwin slot properties ABI");
    test_poll_and_wrap();
    test_cross_process();
    test_bad_frame();
    puts("PASS: Skywalk packet transfer, bounded rings and poll readiness");
    return 0;
}
