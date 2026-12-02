#ifndef NEXUS_USERMODE_H
#define NEXUS_USERMODE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define NEXUS_USERMODE_OUTPUT_MAX 256U

/* Allocate an isolated low user mapping and run the ring-3 exit self-test. */
bool usermode_run_selftest(void);
bool usermode_execute(uint64_t root_physical, uint64_t entry_point,
                      uint64_t stack_pointer, uint64_t kernel_stack_top,
                      uint64_t *exit_status);
bool usermode_sys_write(uint64_t user_address, uint64_t length);
int64_t usermode_sys_write_count(uint64_t descriptor,
                                 uint64_t user_address, uint64_t length);
/* Copy the most recent native process's bounded write(1, ...) output. */
size_t usermode_console_output_copy(char *destination, size_t capacity,
                                    bool *truncated);
int64_t usermode_sys_open(uint64_t user_path);
int64_t usermode_sys_open_flags(uint64_t user_path, bool close_on_exec);
int64_t usermode_sys_open_directory(uint64_t user_path,
                                    bool close_on_exec);
int64_t usermode_sys_getdents64(uint64_t descriptor,
                               uint64_t user_buffer, uint64_t count);
int64_t usermode_sys_dup(uint64_t old_descriptor);
int64_t usermode_sys_dup2(uint64_t old_descriptor, uint64_t new_descriptor,
                          bool close_on_exec, bool same_is_success);
int64_t usermode_sys_readv(uint64_t descriptor, uint64_t user_iov,
                           uint64_t iov_count);
int64_t usermode_sys_pread64(uint64_t descriptor, uint64_t user_buffer,
                             uint64_t length, uint64_t offset);
int64_t usermode_sys_writev(uint64_t descriptor, uint64_t user_iov,
                            uint64_t iov_count);
int64_t usermode_sys_read(uint64_t descriptor, uint64_t user_buffer,
                          uint64_t length);
int64_t usermode_sys_mmap_file(uint64_t descriptor, uint64_t file_offset,
                               uint64_t user_address, uint64_t length);
int64_t usermode_sys_close(uint64_t descriptor);
int64_t usermode_sys_fcntl(uint64_t descriptor, uint64_t command,
                           uint64_t argument);
int64_t usermode_sys_fstat(uint64_t descriptor,
                             uint64_t user_stat);
int64_t usermode_sys_lseek(uint64_t descriptor, uint64_t offset,
                           uint64_t whence);
int64_t usermode_sys_nanosleep(uint64_t user_request,
                               uint64_t user_remainder);
int64_t usermode_sys_getcwd(uint64_t user_buffer,
                              uint64_t buffer_size);
int64_t usermode_sys_access(uint64_t user_path, uint64_t mode);
int64_t usermode_sys_statx(uint64_t directory_fd,
                           uint64_t user_path, uint64_t flags,
                           uint64_t mask, uint64_t user_statx);
int64_t usermode_sys_newfstatat(uint64_t directory_fd,
                                uint64_t user_path,
                                uint64_t user_stat,
                                uint64_t flags);
int64_t usermode_sys_file_write(uint64_t user_path, uint64_t user_buffer,
                                uint64_t length);
int64_t usermode_sys_input_poll(uint64_t user_event);
int64_t usermode_sys_display_info(uint64_t user_info);
int64_t usermode_sys_clock_ticks(void);
int64_t usermode_sys_framebuffer_blit(uint64_t user_request);
int64_t usermode_sys_frame_present(void);
int64_t usermode_sys_game_perf_query(uint64_t user_telemetry);
int64_t usermode_sys_sleep_ticks(uint64_t ticks);
int64_t usermode_sys_gamepad_poll(uint64_t user_event);
int64_t usermode_sys_audio_write(uint64_t user_samples,
                                 uint64_t sample_frames);
int64_t usermode_sys_cpu_info(uint64_t user_info);

extern volatile uint64_t usermode_exit_status;
extern volatile bool usermode_exit_seen;
extern volatile bool usermode_write_rejected;
void nexus_user_return(void);

#endif
