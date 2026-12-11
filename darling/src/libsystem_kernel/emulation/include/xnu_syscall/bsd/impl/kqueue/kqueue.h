#ifndef LINUX_KQUEUE_H
#define LINUX_KQUEUE_H

long sys_kqueue(void);

int kqueue_close(int fd);
void kqueue_closed_fd(int fd);
void kqueue_atfork(void);

#endif // LINUX_KQUEUE_H
