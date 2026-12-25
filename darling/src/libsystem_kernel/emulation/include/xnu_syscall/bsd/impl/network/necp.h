#ifndef LINUX_NECP_H
#define LINUX_NECP_H

#include <stdint.h>
#include <stddef.h>

long sys_necp_open(int flags);
long sys_necp_client_action(int necp_fd, uint32_t action, uint8_t* client_id, size_t client_id_len, uint8_t* buffer, size_t buffer_size);
long sys_necp_session_open(int flags);
long sys_necp_session_action(int necp_fd, uint32_t action, const uint8_t* in_buffer, size_t in_buffer_length, uint8_t* out_buffer, size_t out_buffer_length);

#endif // LINUX_NECP_H
