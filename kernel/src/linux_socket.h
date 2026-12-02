#ifndef NEXUS_LINUX_SOCKET_H
#define NEXUS_LINUX_SOCKET_H

#include <stdbool.h>
#include <stdint.h>

#define NEXUS_LINUX_SOCKET_FD_BASE 11U
#define NEXUS_LINUX_SOCKET_MAX 8U

bool nexus_linux_socket_is_fd(uint64_t descriptor);
int64_t nexus_linux_socket_create(uint64_t domain, uint64_t type,
                                  uint64_t protocol);
int64_t nexus_linux_socket_connect(uint64_t descriptor,
                                   uint64_t user_address,
                                   uint64_t address_length);
int64_t nexus_linux_socket_bind(uint64_t descriptor,
                                uint64_t user_address,
                                uint64_t address_length);
int64_t nexus_linux_socket_send(uint64_t descriptor, uint64_t user_buffer,
                                uint64_t length, uint64_t flags);
int64_t nexus_linux_socket_recv(uint64_t descriptor, uint64_t user_buffer,
                                uint64_t length, uint64_t flags);
int64_t nexus_linux_socket_readv(uint64_t descriptor, uint64_t user_iov,
                                 uint64_t iov_count);
int64_t nexus_linux_socket_writev(uint64_t descriptor, uint64_t user_iov,
                                  uint64_t iov_count);
int64_t nexus_linux_socket_sendto(uint64_t descriptor, uint64_t user_buffer,
                                  uint64_t length, uint64_t flags,
                                  uint64_t user_address,
                                  uint64_t address_length);
int64_t nexus_linux_socket_recvfrom(uint64_t descriptor,
                                    uint64_t user_buffer, uint64_t length,
                                    uint64_t flags, uint64_t user_address,
                                    uint64_t user_address_length);
int64_t nexus_linux_socket_close(uint64_t descriptor);
int64_t nexus_linux_socket_dup(uint64_t old_descriptor);
int64_t nexus_linux_socket_dup2(uint64_t old_descriptor,
                                uint64_t new_descriptor,
                                bool close_on_exec,
                                bool same_is_success);
int64_t nexus_linux_socket_fcntl(uint64_t descriptor, uint64_t command,
                                 uint64_t argument);
int64_t nexus_linux_socket_fstat(uint64_t descriptor, uint64_t user_stat);
int64_t nexus_linux_socket_getsockopt(uint64_t descriptor, uint64_t level,
                                      uint64_t option, uint64_t user_value,
                                      uint64_t user_length);
int64_t nexus_linux_socket_setsockopt(uint64_t descriptor, uint64_t level,
                                      uint64_t option, uint64_t user_value,
                                      uint64_t value_length);
void nexus_linux_socket_process_remove(uint32_t pid);

#endif
