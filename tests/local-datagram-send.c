// Copyright (C) 2026 Lubos Dolezel
#include <errno.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

static int saturated(int fd, const struct sockaddr_un *peer, socklen_t address_size)
{
    char bytes[1024] = { 0 };
    struct iovec iov = { .iov_base = bytes, .iov_len = sizeof(bytes) };
    struct msghdr msg = { .msg_name = (void *)peer, .msg_namelen = address_size,
        .msg_iov = &iov, .msg_iovlen = 1 };
    struct timeval limit = { .tv_usec = 250000 };
    if (setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &limit, sizeof(limit)) < 0)
        return 2;
    unsigned sends = 0;
    for (; sends < 32768; sends++)
        if (sendto(fd, bytes, sizeof(bytes), 0, (const struct sockaddr *)peer, address_size) < 0)
            break;
    int sendto_error = errno;
    int result = sendmsg(fd, &msg, 0);
    int sendmsg_error = errno;
    printf("connected=%d packets=%u sendto_errno=%d sendmsg_result=%d sendmsg_errno=%d\n",
        peer == NULL, sends, sendto_error, result, sendmsg_error);
    return sends == 0 || sends == 32768 || sendto_error != ENOBUFS ||
        result >= 0 || sendmsg_error != ENOBUFS;
}

static int check_stream(void)
{
    int pair[2];
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, pair) < 0)
        return 1;
    char bytes[1024] = { 0 };
    int error = 0;
    for (unsigned i = 0; i < 32768; i++) {
        if (send(pair[0], bytes, sizeof(bytes), MSG_DONTWAIT) < 0) {
            error = errno;
            break;
        }
    }
    printf("stream_full_errno=%d\n", error);
    close(pair[0]);
    close(pair[1]);
    return error != EAGAIN;
}

int main(void)
{
    alarm(9);
    int pair[2];
    int cap = 4096;
    if (socketpair(AF_UNIX, SOCK_DGRAM, 0, pair) < 0 ||
        setsockopt(pair[1], SOL_SOCKET, SO_RCVBUF, &cap, sizeof(cap)) < 0)
        return 3;
    int connected = saturated(pair[0], NULL, 0);
    close(pair[0]);
    close(pair[1]);
    struct sockaddr_un addr = { .sun_family = AF_UNIX };
    char temp[] = "/tmp/local-dgram.XXXXXX";
    if (!mkdtemp(temp))
        return 4;
    snprintf(addr.sun_path, sizeof(addr.sun_path), "%s/in", temp);
    addr.sun_len = SUN_LEN(&addr);
    int server = socket(AF_UNIX, SOCK_DGRAM, 0);
    int client = socket(AF_UNIX, SOCK_DGRAM, 0);
    if (server < 0 || client < 0 ||
        setsockopt(server, SOL_SOCKET, SO_RCVBUF, &cap, sizeof(cap)) < 0 ||
        bind(server, (const struct sockaddr *)&addr, addr.sun_len) < 0)
        return 5;
    int unconnected = saturated(client, &addr, addr.sun_len);
    close(client);
    close(server);
    unlink(addr.sun_path);
    rmdir(temp);
    int stream = check_stream();
    return connected || unconnected || stream;
}
