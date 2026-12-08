#ifndef LINUX_NECP_H
#define LINUX_NECP_H

#include <stdint.h>
#include <stddef.h>

long sys_necp_open(int flags);
long sys_necp_client_action(int necp_fd, uint32_t action, uint8_t* client_id, size_t client_id_len, uint8_t* buffer, size_t buffer_size);

#endif // LINUX_NECP_H
