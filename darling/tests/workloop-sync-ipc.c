/* Copyright (C) 2026 Lubos Dolezel */

/*
 * kevent_id workloop NOTE_WL_SYNC_IPC changes (what libdispatch adds when it hands a mach message to a workloop):
 * the change is validated like the kernel validates it, and an attach that is accepted reports ENOENT, the kernel's
 * answer when there is no priority-inheritance chain to extend, which callers treat as "nothing to do".
 * Before the change every such request failed with ENOTSUP and libdispatch crashed the process on it.
 *
 * Compile with the Darling SDK and run in the guest; prints "ok" and returns 0.
 */
#define PRIVATE 1
#include <dlfcn.h>
#include <errno.h>
#include <mach/mach.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/event.h>

static const uint64_t loop_id = 0x90002b000;
static int (*submit)(uint64_t, const struct kevent_qos_s *, int, struct kevent_qos_s *,
                     int, void *, size_t *, unsigned);
static uint64_t word = 0x1234;

/* returns 0 or the errno value the workloop reported for the change */
static int change(uint64_t ident, unsigned int fflags, unsigned short flags, uint64_t address, uint64_t value)
{
    struct kevent_qos_s note = {
        .ident = ident, .filter = EVFILT_WORKLOOP, .flags = flags, .fflags = fflags,
    };
    note.ext[EV_EXTIDX_WL_ADDR] = address;
    note.ext[EV_EXTIDX_WL_MASK] = ~(uint64_t)0;
    note.ext[EV_EXTIDX_WL_VALUE] = value;
    struct kevent_qos_s result;
    memset(&result, 0, sizeof(result));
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

int main(void)
{
    setvbuf(stdout, NULL, _IOLBF, 0);
    submit = dlsym(RTLD_DEFAULT, "kevent_id");
    if (!submit)
        return 2;

    mach_port_t port;
    if (mach_port_allocate(mach_task_self(), MACH_PORT_RIGHT_RECEIVE, &port) != KERN_SUCCESS)
        return 3;
    uint64_t address = (uint64_t)(uintptr_t)&word;
    unsigned int attach = NOTE_WL_SYNC_IPC | NOTE_WL_IGNORE_ESTALE;

    expect("attach, the word has the expected value", change(port, attach, EV_ADD | EV_DISABLE, address, 0x1234), ENOENT);
    expect("attach without a word to compare", change(port, attach, EV_ADD | EV_DISABLE, 0, 0), ENOENT);
    expect("attach, the word differs and the mismatch is ignored", change(port, attach, EV_ADD | EV_DISABLE, address, 0x99), 0);
    expect("attach, the word differs", change(port, NOTE_WL_SYNC_IPC, EV_ADD | EV_DISABLE, address, 0x99), ESTALE);
    expect("attach, the word is not readable", change(port, attach, EV_ADD | EV_DISABLE, 0x8, 0), EFAULT);

    expect("attach that is not disabled", change(port, attach, EV_ADD, address, 0x1234), EINVAL);
    expect("attach with a QoS update", change(port, attach | NOTE_WL_UPDATE_QOS, EV_ADD | EV_DISABLE, address, 0x1234), EINVAL);
    expect("attach discovering the owner", change(port, attach | NOTE_WL_DISCOVER_OWNER, EV_ADD | EV_DISABLE, address, 0x1234), EINVAL);

    expect("ending the hand-off", change(port, NOTE_WL_SYNC_IPC, EV_ADD | EV_DELETE | EV_ENABLE, 0, 0), ENOENT);
    expect("enabling without deleting", change(port, NOTE_WL_SYNC_IPC, EV_ENABLE, 0, 0), EINVAL);

    if (failures)
        return 1;
    printf("ok\n");
    return 0;
}
