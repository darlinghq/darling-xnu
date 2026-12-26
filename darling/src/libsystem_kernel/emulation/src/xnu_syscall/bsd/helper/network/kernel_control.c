/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (C) 2026 Lubos Dolezel */
#include <darling/emulation/xnu_syscall/bsd/helper/network/kernel_control.h>

#include <sys/types.h> // net/if_utun.h needs u_int64_t, which <stdint.h> no longer declares
#include <net/if_utun.h>
#include <sys/errno.h>
#include <sys/fcntl.h>
#include <sys/kern_control.h>
#include <sys/socket.h>
#include <sys/sys_domain.h>

#include <darling/emulation/common/base.h>
#include <darling/emulation/conversion/errno.h>
#include <darling/emulation/conversion/common_at.h>
#include <darling/emulation/conversion/fcntl/open.h>
#include <darling/emulation/linux_premigration/linux-syscalls/linux.h>
#include <darling/emulation/xnu_syscall/bsd/helper/misc/nofile_limit.h>
#include <darling/emulation/xnu_syscall/bsd/helper/network/nosigpipe.h>
#include <darling/emulation/xnu_syscall/bsd/impl/fcntl/fcntl.h>
#include <darlingserver/rpc.h>
#include <string.h>

// The name of the source-address control (NETSRC_CTLNAME in xnu's bsd/net/netsrc.h).
#define NETSRC_CONTROL_NAME "com.apple.netsrc"

// The identifier belongs to the kernel-control namespace of darlingserver.
enum {
    utun_control_id = 1,
    netsrc_control_id = 2,
    linux_tunsetiff = 0x400454ca,
    linux_iff_tun = 0x0001,
    linux_iff_tun_excl = 0x8000,
    linux_ifnamsiz = 16,
};

static unsigned utun_name(char *name, uint32_t index)
{
    char digits[10];
    unsigned count = 0;
    do {
        digits[count++] = '0' + index % 10;
        index /= 10;
    } while (index);
    memcpy(name, "utun", 4);
    for (unsigned i = 0; i < count; ++i)
        name[4 + i] = digits[count - 1 - i];
    name[4 + count] = '\0';
    return 4 + count + 1;
}

int kernel_control_open(int type, int protocol)
{
    if (protocol != SYSPROTO_CONTROL)
        return -EPROTONOSUPPORT;
    if (type != SOCK_DGRAM)
        return -ESOCKTNOSUPPORT;

    int fd = -1;
    int status = dserver_rpc_kernel_control_open(&fd);
    if (status < 0)
        return errno_linux_to_bsd(status);
    fd = nofile_limit_check_new(fd);
    if (fd < 0)
        return fd;

    status = sys_fcntl_nocancel(fd, F_SETFD, 0);
    if (status < 0) {
        LINUX_SYSCALL(__NR_close, fd);
        return status;
    }
    nosigpipe_created(fd);
    return fd;
}

int kernel_control_query(int fd, uint32_t *unit)
{
    int status = sys_fcntl_nocancel(fd, F_GETFD, 0);
    if (status < 0)
        return status;
    return errno_linux_to_bsd(dserver_rpc_kernel_control_query(fd, unit));
}

int kernel_control_ioctl(int fd, void *argument)
{
    uint32_t unit;
    int status = kernel_control_query(fd, &unit);
    if (status < 0)
        return status;
    if (!argument)
        return -EFAULT;

    struct ctl_info *info = argument;
    if (strncmp(info->ctl_name, UTUN_CONTROL_NAME, sizeof info->ctl_name) == 0)
        info->ctl_id = utun_control_id;
    else if (strncmp(info->ctl_name, NETSRC_CONTROL_NAME, sizeof info->ctl_name) == 0)
        info->ctl_id = netsrc_control_id;
    else
        return -ENOENT;
    return 0;
}

int kernel_control_connect(int fd, const void *address, int length)
{
    if (length < (int)sizeof(struct sockaddr_ctl))
        return -EINVAL;

    struct sockaddr_ctl target;
    memcpy(&target, address, sizeof target);
    if (target.sc_family != AF_SYSTEM || target.ss_sysaddr != AF_SYS_CONTROL)
        return -EINVAL;

    uint32_t current;
    int status = kernel_control_query(fd, &current);
    if (status < 0)
        return status;
    if (current)
        return -EISCONN;
    // The source-address control answers from darlingserver; it has no unit.
    // Test: darling/tests/netsrc-control.c
    if (target.sc_id == netsrc_control_id)
        return errno_linux_to_bsd(dserver_rpc_kernel_control_attach_netsrc(fd));
    if (target.sc_id != utun_control_id)
        return -ENOENT;

    // The syscall uses the guest thread's Linux network namespace and
    // credentials. TUNSETIFF checks CAP_NET_ADMIN there. The daemon receives
    // only the resulting open file description.
    int tun = LINUX_SYSCALL(__NR_openat, LINUX_AT_FDCWD, "/dev/net/tun",
        LINUX_O_RDWR | LINUX_O_NONBLOCK | LINUX_O_CLOEXEC, 0);
    if (tun < 0)
        return errno_linux_to_bsd(tun);

    // Enough space for the Linux ifreq on both native and compat32 guests.
    struct {
        char name[linux_ifnamsiz];
        unsigned char flags[2];
        char padding[22];
    } request = {0};
    unsigned flags = linux_iff_tun | linux_iff_tun_excl;
    request.flags[0] = flags & 0xff;
    request.flags[1] = flags >> 8;
    if (target.sc_unit)
        utun_name(request.name, target.sc_unit - 1);
    else
        memcpy(request.name, "utun%d", sizeof "utun%d");

    status = LINUX_SYSCALL(__NR_ioctl, tun, linux_tunsetiff, &request);
    if (status >= 0)
        status = dserver_rpc_kernel_control_attach_utun(fd, tun, &current);
    LINUX_SYSCALL(__NR_close, tun);
    return errno_linux_to_bsd(status);
}

int kernel_control_getsockopt(int fd, int option, void *value, int *length)
{
    uint32_t unit;
    int status = kernel_control_query(fd, &unit);
    if (status < 0)
        return status;
    if (!unit)
        return -EINVAL;
    if (option == UTUN_OPT_ENABLE_CHANNEL || option == UTUN_OPT_GET_CHANNEL_UUID) {
        uint64_t id[2];
        if (!length)
            return -EFAULT;
        if (option == UTUN_OPT_ENABLE_CHANNEL && *length != sizeof(int))
            return -EMSGSIZE;
        status = errno_linux_to_bsd(dserver_rpc_kernel_control_channel_id(fd, &id[0], &id[1]));
        if (option == UTUN_OPT_ENABLE_CHANNEL) {
            if (status < 0 && status != -ENXIO)
                return status;
            if (!value)
                return -EFAULT;
            int enabled = status == 0;
            memcpy(value, &enabled, sizeof enabled);
        } else {
            if (status < 0)
                return status;
            if (*length != sizeof id)
                return -EMSGSIZE;
            if (!value)
                return -EFAULT;
            memcpy(value, id, sizeof id);
        }
        return 0;
    }
    if (option != UTUN_OPT_IFNAME)
        return -ENOPROTOOPT;
    if (!value || !length)
        return -EFAULT;

    char name[linux_ifnamsiz];
    int required = utun_name(name, unit - 1);
    if (*length < required)
        return -EINVAL;
    memcpy(value, name, required);
    *length = required;
    return 0;
}

int kernel_control_setsockopt(int fd, int option, const void *value, int length)
{
    uint32_t unit;
    int status = kernel_control_query(fd, &unit);
    if (status < 0)
        return status;
    if (!unit)
        return -EINVAL;
    if (option != UTUN_OPT_ENABLE_CHANNEL)
        return -ENOPROTOOPT;
    if (length != sizeof(int))
        return -EMSGSIZE;
    if (!value)
        return -EFAULT;
    int enabled;
    memcpy(&enabled, value, sizeof enabled);
    return errno_linux_to_bsd(dserver_rpc_kernel_control_set_channel(fd, enabled != 0));
}

__attribute__((visibility("hidden")))
int darling_skywalk_open(const unsigned char id[16], uint32_t port)
{
    uint64_t parts[2];
    memcpy(parts, id, sizeof parts);
    int fd = -1;
    int status = dserver_rpc_skywalk_open_channel(parts[0], parts[1], port, &fd);
    if (status < 0)
        return errno_linux_to_bsd(status);
    fd = nofile_limit_check_new(fd);
    if (fd < 0)
        return fd;
    status = sys_fcntl_nocancel(fd, F_SETFD, FD_CLOEXEC);
    if (status < 0) {
        LINUX_SYSCALL(__NR_close, fd);
        return status;
    }
    return fd;
}
