#ifndef LINUX_KQUEUE_H
#define LINUX_KQUEUE_H

#include <stdbool.h>

long sys_kqueue(void);

int kqueue_close(int fd);
void kqueue_closed_fd(int fd);
void kqueue_atfork(void);
void kqueue_prefork(void);
void kqueue_postfork(bool child);

#endif // LINUX_KQUEUE_H
