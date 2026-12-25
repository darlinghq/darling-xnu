/* Copyright (C) 2026 Lubos Dolezel */

/*
 * mk_timer_arm_leeway (Mach trap 95) arms a timer port like mk_timer_arm with an allowed lateness and an urgency
 * flag: the port gets its message when the expiry time is reached, and mk_timer_cancel reports the expiry.
 * An unknown port name is rejected. The arguments are in the order of <mach/mk_timer.h>: name, flags, expiry, leeway.
 *
 * Compile with the Darling SDK and run in the guest; prints "ok" and returns 0.
 */
#include <mach/mach.h>
#include <mach/mach_time.h>
#include <stdint.h>
#include <stdio.h>
#include <time.h>

extern mach_port_name_t mk_timer_create(void);
extern kern_return_t mk_timer_destroy(mach_port_name_t);
extern kern_return_t mk_timer_cancel(mach_port_name_t, uint64_t *result_time);
/* the order of <mach/mk_timer.h> */
extern kern_return_t mk_timer_arm_leeway(mach_port_name_t, uint64_t flags, uint64_t expire_time, uint64_t leeway);

static int failures;

static void check(int ok, const char *what)
{
    if (!ok) {
        printf("FAIL: %s\n", what);
        ++failures;
    }
}

static double now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1e3 + ts.tv_nsec / 1e6;
}

int main(void)
{
    mach_timebase_info_data_t tb;
    mach_timebase_info(&tb);
    const uint64_t ticks_per_ms = (uint64_t)(1e6 * tb.denom / tb.numer);

    mach_port_name_t timer = mk_timer_create();
    check(timer != MACH_PORT_NULL, "timer created");

    struct { mach_msg_header_t header; mach_msg_trailer_t trailer; char pad[64]; } msg;

    /* urgency flags 0 and 1, a leeway of 50 ms: fires at the expiry, not before */
    for (uint64_t flags = 0; flags <= 1; ++flags) {
        double start = now_ms();
        kern_return_t kr = mk_timer_arm_leeway(timer, flags, mach_absolute_time() + 200 * ticks_per_ms, 50 * ticks_per_ms);
        check(kr == KERN_SUCCESS, "arm with leeway");
        kr = mach_msg(&msg.header, MACH_RCV_MSG | MACH_RCV_TIMEOUT, 0, sizeof(msg), timer, 3000, MACH_PORT_NULL);
        double waited = now_ms() - start;
        check(kr == KERN_SUCCESS, "the armed timer fires");
        check(waited >= 190 && waited <= 700, "it fires after the expiry time");
    }

    /* armed far away with either urgency flag (the second argument), it does not fire early */
    for (uint64_t flags = 0; flags <= 1; ++flags) {
        check(mk_timer_arm_leeway(timer, flags, mach_absolute_time() + 5000 * ticks_per_ms, ticks_per_ms) == KERN_SUCCESS, "arm far away with flags");
        kern_return_t kr = mach_msg(&msg.header, MACH_RCV_MSG | MACH_RCV_TIMEOUT, 0, sizeof(msg), timer, 300, MACH_PORT_NULL);
        check(kr == MACH_RCV_TIMED_OUT, "a timer armed far away does not fire early");
        uint64_t ignored;
        mk_timer_cancel(timer, &ignored);
    }

    /* cancel reports the expiry and nothing arrives */
    uint64_t expire = mach_absolute_time() + 5000 * ticks_per_ms, cancelled = 0;
    check(mk_timer_arm_leeway(timer, 0, expire, 0) == KERN_SUCCESS, "arm far away");
    check(mk_timer_cancel(timer, &cancelled) == KERN_SUCCESS, "cancel");
    check(cancelled >= expire - 50 * ticks_per_ms && cancelled <= expire + 50 * ticks_per_ms, "cancel reports the expiry");
    kern_return_t kr = mach_msg(&msg.header, MACH_RCV_MSG | MACH_RCV_TIMEOUT, 0, sizeof(msg), timer, 100, MACH_PORT_NULL);
    check(kr == MACH_RCV_TIMED_OUT, "a cancelled timer does not fire");

    /* re-arming an armed timer replaces the expiry */
    check(mk_timer_arm_leeway(timer, 0, mach_absolute_time() + 5000 * ticks_per_ms, 0) == KERN_SUCCESS, "arm far away again");
    double start = now_ms();
    check(mk_timer_arm_leeway(timer, 0, mach_absolute_time() + 100 * ticks_per_ms, 0) == KERN_SUCCESS, "re-arm sooner");
    kr = mach_msg(&msg.header, MACH_RCV_MSG | MACH_RCV_TIMEOUT, 0, sizeof(msg), timer, 3000, MACH_PORT_NULL);
    check(kr == KERN_SUCCESS && now_ms() - start < 2000, "the later expiry is replaced");

    mk_timer_destroy(timer);
    check(mk_timer_arm_leeway(timer, 0, mach_absolute_time() + ticks_per_ms, 0) != KERN_SUCCESS, "destroyed timer is rejected");
    check(mk_timer_arm_leeway(0x7fff0003, 0, mach_absolute_time() + ticks_per_ms, 0) != KERN_SUCCESS, "unknown name is rejected");

    if (failures)
        return 1;
    puts("ok");
    return 0;
}
