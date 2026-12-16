// Copyright (C) 2026 Lubos Dolezel
// Checks BSDTHREAD_CTL_SET_SELF against the requested Mach QoS policy.
#define PRIVATE 1
#include <dlfcn.h>
#include <errno.h>
#include <mach/mach.h>
#include <mach/thread_policy.h>
#include <stdint.h>
#include <stdio.h>

// XNU bsd/pthread/bsdthread_private.h and workqueue_internal.h.
enum { set_self = 0x100, set_qos = 1, set_voucher = 2 };
#ifndef THREAD_QOS_POLICY
#define THREAD_QOS_POLICY 9
#define THREAD_QOS_UNSPECIFIED 0
#define THREAD_QOS_UTILITY 3
#define THREAD_QOS_USER_INITIATED 5
struct thread_qos_policy { integer_t qos_tier; integer_t tier_importance; };
#endif

typedef int (*bsdthread_ctl)(uint32_t, uintptr_t, uintptr_t, uintptr_t);

static int expect_policy(thread_t thread, boolean_t use_default, int tier, int importance)
{
    struct thread_qos_policy policy = {0};
    mach_msg_type_number_t count = sizeof(policy) / sizeof(integer_t);
    kern_return_t result = thread_policy_get(thread, THREAD_QOS_POLICY, (thread_policy_t)&policy,
        &count, &use_default);
    if (result != KERN_SUCCESS || policy.qos_tier != tier || policy.tier_importance != importance) {
        fprintf(stderr, "policy result=%d, have %d/%d, expected %d/%d\n",
            result, policy.qos_tier, policy.tier_importance, tier, importance);
        return 0;
    }
    return 1;
}

static int call_error(bsdthread_ctl ctl, uintptr_t priority, uintptr_t voucher, uintptr_t flags)
{
    int result = ctl(set_self, priority, voucher, flags);
    if (result == 0)
        return 0;
    return result == -1 ? errno : result;
}

int main(void)
{
    bsdthread_ctl ctl = (bsdthread_ctl)dlsym(RTLD_DEFAULT, "__bsdthread_ctl");
    if (!ctl) {
        fprintf(stderr, "Missing __bsdthread_ctl\n");
        return 2;
    }
    const uintptr_t utility_minus_five = 0x4fa;
    const uintptr_t initiated_minus_two = 0x10fd;
    thread_t thread = mach_thread_self();
    mach_port_t non_voucher;
    if (mach_port_allocate(mach_task_self(), MACH_PORT_RIGHT_RECEIVE, &non_voucher) != KERN_SUCCESS)
        return 2;
    int utility = call_error(ctl, utility_minus_five, 0, set_qos);
    int utility_read = expect_policy(thread, FALSE, THREAD_QOS_UTILITY, -5);
    int default_read = expect_policy(thread, TRUE, THREAD_QOS_UNSPECIFIED, 0);
    int invalid = call_error(ctl, 0, 0, set_qos);
    int unchanged = expect_policy(thread, FALSE, THREAD_QOS_UTILITY, -5);
    int voucher_only_failure = call_error(ctl, initiated_minus_two, non_voucher, set_qos | set_voucher);
    int initiated_read = expect_policy(thread, FALSE, THREAD_QOS_USER_INITIATED, -2);
    int both_invalid = call_error(ctl, 0, non_voucher, set_qos | set_voucher);
    mach_port_mod_refs(mach_task_self(), non_voucher, MACH_PORT_RIGHT_RECEIVE, -1);
    mach_port_deallocate(mach_task_self(), thread);

    printf("utility=%d utility_read=%d default_read=%d invalid=%d unchanged=%d voucher_error=%d initiated_read=%d both_invalid=%d\n",
        utility, utility_read, default_read, invalid, unchanged, voucher_only_failure, initiated_read, both_invalid);
    return utility != 0 || !utility_read || !default_read || invalid != EINVAL || !unchanged ||
        voucher_only_failure != ENOENT || !initiated_read || both_invalid != EBADMSG;
}
