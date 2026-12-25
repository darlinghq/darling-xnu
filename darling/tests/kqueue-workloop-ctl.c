/* Copyright (C) 2026 Lubos Dolezel */

/*
 * kqueue_workloop_ctl: KQ_WORKLOOP_CREATE makes a workloop that exists until KQ_WORKLOOP_DESTROY, and the
 * parameter block is validated the way the kernel validates it:
 *   - a block whose first word is not its own size is EINVAL, an unknown or zero ID is not accepted
 *   - at least one of the flags selecting a scheduling parameter is required, and each selected parameter has a range
 *   - creating an ID that exists is EEXIST, destroying one that does not is ENOENT
 * A created workloop can be addressed by kevent_id with KEVENT_FLAG_DYNAMIC_KQ_MUST_EXIST before and until it is
 * destroyed. Before the change the call itself was not implemented.
 *
 * Compile with the Darling SDK and run in the guest; prints "ok" and returns 0.
 */
#define PRIVATE 1
#include <dlfcn.h>
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/event.h>

#define KQ_WORKLOOP_CREATE 0x01
#define KQ_WORKLOOP_DESTROY 0x02
#define KQ_WORKLOOP_CREATE_SCHED_PRI 0x01
#define KQ_WORKLOOP_CREATE_SCHED_POL 0x02
#define KQ_WORKLOOP_CREATE_CPU_PERCENT 0x04

struct params {
    int kqwlp_version;
    int kqwlp_flags;
    uint64_t kqwlp_id;
    int kqwlp_sched_pri;
    int kqwlp_sched_pol;
    int kqwlp_cpu_percent;
    int kqwlp_cpu_refillms;
} __attribute__((packed));

static int (*control)(uintptr_t, uint64_t, void *, size_t);
static int (*submit)(uint64_t, const struct kevent_qos_s *, int, struct kevent_qos_s *,
                     int, void *, size_t *, unsigned);
static int failures;

static void expect(const char *what, int got, int wanted)
{
    if (got != wanted) {
        printf("FAIL: %s: %d, expected %d\n", what, got, wanted);
        ++failures;
    }
}

/* 0 or the errno of the call */
static int ctl(uintptr_t cmd, struct params p, size_t size)
{
    return control(cmd, 0, &p, size) < 0 ? errno : 0;
}

static struct params make(uint64_t id, int flags)
{
    struct params p = { .kqwlp_version = sizeof(struct params), .kqwlp_flags = flags, .kqwlp_id = id };
    p.kqwlp_sched_pri = 20;
    p.kqwlp_sched_pol = 1;
    p.kqwlp_cpu_percent = 50;
    p.kqwlp_cpu_refillms = 10;
    return p;
}

/* 0 or the errno of addressing an existing workloop without changes */
static int must_exist(uint64_t id)
{
    return submit(id, NULL, 0, NULL, 0, NULL, NULL,
                  KEVENT_FLAG_WORKLOOP | KEVENT_FLAG_IMMEDIATE | KEVENT_FLAG_DYNAMIC_KQ_MUST_EXIST) < 0 ? errno : 0;
}

int main(void)
{
    setvbuf(stdout, NULL, _IOLBF, 0);
    control = dlsym(RTLD_DEFAULT, "__kqueue_workloop_ctl");
    submit = dlsym(RTLD_DEFAULT, "kevent_id");
    if (!control || !submit)
        return 2;

    const uint64_t id = 0x90002c000, other = 0x90002c100;
    const int pri = KQ_WORKLOOP_CREATE_SCHED_PRI;

    expect("destroy of an unknown workloop", ctl(KQ_WORKLOOP_DESTROY, make(id, pri), sizeof(struct params)), ENOENT);
    expect("kevent_id on an unknown workloop", must_exist(id), ENOENT);

    expect("block of the wrong size", ctl(KQ_WORKLOOP_CREATE, make(id, pri), sizeof(struct params) - 4), EINVAL);
    expect("block too short for the size word", ctl(KQ_WORKLOOP_CREATE, make(id, pri), 2), EINVAL);
    expect("no parameter flag", ctl(KQ_WORKLOOP_CREATE, make(id, 0), sizeof(struct params)), EINVAL);
    struct params p = make(id, pri);
    p.kqwlp_sched_pri = 0;
    expect("priority below the range", ctl(KQ_WORKLOOP_CREATE, p, sizeof(p)), EINVAL);
    p.kqwlp_sched_pri = 64;
    expect("priority above the range", ctl(KQ_WORKLOOP_CREATE, p, sizeof(p)), EINVAL);
    p = make(id, KQ_WORKLOOP_CREATE_SCHED_POL);
    p.kqwlp_sched_pol = 3;
    expect("unknown policy", ctl(KQ_WORKLOOP_CREATE, p, sizeof(p)), EINVAL);
    p = make(id, KQ_WORKLOOP_CREATE_CPU_PERCENT);
    p.kqwlp_cpu_percent = 101;
    expect("cpu percentage above the range", ctl(KQ_WORKLOOP_CREATE, p, sizeof(p)), EINVAL);
    p = make(id, KQ_WORKLOOP_CREATE_CPU_PERCENT);
    p.kqwlp_cpu_refillms = 0;
    expect("refill interval below the range", ctl(KQ_WORKLOOP_CREATE, p, sizeof(p)), EINVAL);
    expect("zero ID", ctl(KQ_WORKLOOP_CREATE, make(0, pri), sizeof(struct params)), EINVAL);
    expect("a rejected create leaves no workloop", must_exist(id), ENOENT);

    /* a parameter that is not selected by the flags is not checked */
    p = make(id, pri);
    p.kqwlp_sched_pol = 99;
    p.kqwlp_cpu_percent = -5;
    expect("create", ctl(KQ_WORKLOOP_CREATE, p, sizeof(p)), 0);
    expect("create of an existing ID", ctl(KQ_WORKLOOP_CREATE, make(id, pri), sizeof(struct params)), EEXIST);
    expect("the created workloop is addressable", must_exist(id), 0);
    expect("it stays", must_exist(id), 0);
    expect("a second workloop", ctl(KQ_WORKLOOP_CREATE, make(other, KQ_WORKLOOP_CREATE_SCHED_POL | KQ_WORKLOOP_CREATE_CPU_PERCENT), sizeof(struct params)), 0);

    expect("destroy", ctl(KQ_WORKLOOP_DESTROY, make(id, pri), sizeof(struct params)), 0);
    expect("destroyed workloop is gone", must_exist(id), ENOENT);
    expect("destroy twice", ctl(KQ_WORKLOOP_DESTROY, make(id, pri), sizeof(struct params)), ENOENT);
    expect("the other workloop is untouched", must_exist(other), 0);
    expect("the ID can be created again", ctl(KQ_WORKLOOP_CREATE, make(id, pri), sizeof(struct params)), 0);
    expect("destroy again", ctl(KQ_WORKLOOP_DESTROY, make(id, pri), sizeof(struct params)), 0);
    expect("destroy the other", ctl(KQ_WORKLOOP_DESTROY, make(other, pri), sizeof(struct params)), 0);

    if (failures)
        return 1;
    puts("ok");
    return 0;
}
