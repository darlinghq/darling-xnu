/* Copyright (C) 2026 Lubos Dolezel */

/*
 * kevent_id workloop sync wakes: several threads may add a wake for one and the same thread (for
 * example to find out which thread owns the workloop), and a thread may add a wake for itself.
 * Each of these succeeds, however often it is repeated; ending the ownership removes the wake.
 *
 * Compile with the Darling SDK and run in the guest; prints "ok" and returns 0.
 */
#define PRIVATE 1
#include <dlfcn.h>
#include <errno.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/event.h>
#include <unistd.h>

static const uint64_t loop_id = 0x90002b000;
static int (*submit)(uint64_t, const struct kevent_qos_s *, int, struct kevent_qos_s *,
                     int, void *, size_t *, unsigned);

/* returns 0 or the errno value the workloop reported for the change */
static int change(uint64_t ident, unsigned int fflags, unsigned short flags)
{
    struct kevent_qos_s note = {
        .ident = ident, .filter = EVFILT_WORKLOOP, .flags = flags, .fflags = fflags,
    };
    struct kevent_qos_s result;
    int count = submit(loop_id, &note, 1, &result, 1, NULL, NULL,
                       KEVENT_FLAG_WORKLOOP | KEVENT_FLAG_IMMEDIATE | KEVENT_FLAG_ERROR_EVENTS);
    return count < 0 ? errno : count ? (int)result.data : 0;
}

static int failures;

static void expect(const char *what, int got, int wanted)
{
    if (got != wanted) {
        printf("FAIL: %s: %d, expected %d\n", what, got, wanted);
        ++failures;
    }
}

static void *other_thread(void *arg)
{
    /* another thread adds a wake for the thread whose id is `*arg`, as when it looks for the owner */
    uint64_t target = *(uint64_t *)arg;
    expect("wake for another thread, from a second thread",
           change(target, NOTE_WL_SYNC_WAKE, EV_ADD | EV_DISABLE), 0);
    return NULL;
}

int main(void)
{
    submit = dlsym(RTLD_DEFAULT, "kevent_id");
    if (!submit)
        return 2;

    uint64_t self = (uint64_t)pthread_mach_thread_np(pthread_self());
    uint64_t other = self + 0x100;

    expect("first wake for another thread", change(other, NOTE_WL_SYNC_WAKE, EV_ADD | EV_DISABLE), 0);
    expect("second wake for the same thread", change(other, NOTE_WL_SYNC_WAKE, EV_ADD | EV_DISABLE), 0);

    pthread_t thread;
    if (pthread_create(&thread, NULL, other_thread, &other))
        return 3;
    pthread_join(thread, NULL);

    expect("wake for the calling thread", change(self, NOTE_WL_SYNC_WAKE, EV_ADD | EV_DISABLE), 0);
    expect("wake for the calling thread again", change(self, NOTE_WL_SYNC_WAKE, EV_ADD | EV_DISABLE), 0);

    expect("ending the ownership of the first thread",
           change(other, NOTE_WL_SYNC_WAKE | NOTE_WL_END_OWNERSHIP, EV_DELETE | EV_ENABLE), 0);
    expect("ending the ownership again", change(other, NOTE_WL_SYNC_WAKE | NOTE_WL_END_OWNERSHIP,
                                                  EV_DELETE | EV_ENABLE), ENOENT);
    expect("ending the ownership of the calling thread",
           change(self, NOTE_WL_SYNC_WAKE | NOTE_WL_END_OWNERSHIP, EV_DELETE | EV_ENABLE), 0);

    if (failures)
        return 1;
    printf("ok\n");
    return 0;
}
