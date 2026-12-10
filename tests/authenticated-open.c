/* SPDX-License-Identifier: GPL-3.0-only */
/* Copyright (C) 2026 Lubos Dolezel */

#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <unistd.h>

int main(int argc, char** argv)
{
    if (argc != 2) {
        return 2;
    }

    int (*authenticated_open)(int, const char*, int, int) =
        dlsym(RTLD_DEFAULT, "openat_authenticated_np");
    if (!authenticated_open) {
        fprintf(stderr, "%s\n", dlerror());
        return 1;
    }

    int directory = open(argv[1], O_RDONLY | O_DIRECTORY);
    if (directory < 0) {
        perror("fixture directory");
        return 1;
    }
    int reference = openat(directory, "fixture", O_RDONLY);
    if (reference < 0) {
        perror("fixture file");
        return 1;
    }

    int fd = authenticated_open(directory, "fixture", O_RDONLY | O_CLOEXEC, reference);
    char content;
    if (fd < 0 || fcntl(fd, F_GETFD) != FD_CLOEXEC ||
        read(fd, &content, 1) != 1 || content != 'x') {
        perror("authenticated open on ordinary Linux filesystem");
        return 1;
    }
    close(fd);
    fd = authenticated_open(directory, "fixture", O_RDONLY, -1);
    if (fd < 0) {
        perror("authenticated open without a reference");
        return 1;
    }
    close(fd);

    if (authenticated_open(directory, "fixture", O_RDONLY, -2) != -1 || errno != EBADF ||
        authenticated_open(directory, "fixture", O_RDONLY, 100000) != -1 || errno != EBADF ||
        authenticated_open(directory, "missing", O_RDONLY, -1) != -1 || errno != ENOENT ||
        authenticated_open(directory, "fixture", O_RDONLY | O_CREAT, -1) != -1 || errno != EINVAL ||
        authenticated_open(directory, "fixture", O_WRONLY, -1) != -1 || errno != EINVAL ||
        authenticated_open(directory, "fixture", O_RDONLY | O_TRUNC, -1) != -1 || errno != EINVAL) {
        fprintf(stderr, "Unexpected authenticated open argument handling (errno %d)\n", errno);
        return 1;
    }

    close(reference);
    close(directory);
    puts("PASS: authenticated open compatibility on ordinary Linux filesystems");
    return 0;
}
