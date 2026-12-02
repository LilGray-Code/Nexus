#include "linux_syscall.h"
#include "linux_socket.h"

#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

static uint64_t mock_read_fd;
static uint64_t mock_read_buffer;
static uint64_t mock_read_length;
static uint64_t mock_pread_args[4];
static uint64_t mock_readv_args[3];
static uint64_t mock_writev_args[3];
static uint64_t mock_dup_args[3];
static uint64_t mock_open_path;
static bool mock_open_cloexec;
static bool mock_open_directory;
static uint64_t mock_fcntl_fd;
static uint64_t mock_fcntl_command;
static uint64_t mock_fcntl_argument;
static uint64_t mock_close_fd;
static uint64_t mock_fstat_fd;
static uint64_t mock_fstat_buffer;
static uint64_t mock_seek_fd;
static uint64_t mock_seek_offset;
static uint64_t mock_seek_whence;
static uint64_t mock_sleep_request;
static uint64_t mock_sleep_remainder;
static uint64_t mock_getcwd_buffer;
static uint64_t mock_getcwd_size;
static uint64_t mock_access_path;
static uint64_t mock_access_mode;
static uint64_t mock_statat_dirfd;
static uint64_t mock_statat_path;
static uint64_t mock_statat_buffer;
static uint64_t mock_statat_flags;
static uint64_t mock_statx_args[5];
static uint64_t mock_getdents_args[3];
static bool mock_socket_active;
static uint64_t mock_socket_args[6];
static uint64_t mock_write_fd;
static uint64_t mock_write_buffer;
static uint64_t mock_write_length;
static uint32_t mock_pid = 71U;
static uint64_t mock_writable_address;
static bool mock_writable_allowed = true;
static uint64_t mock_vm_args[6];
static uint64_t mock_file_map_args[4];
static int64_t mock_file_map_result = 0x2000;
static int64_t mock_protect_result;
static uint32_t mock_unmap_calls;
static int64_t mock_vm_result = 0x1000000000LL;
static uint64_t mock_brk_request;
static uint64_t mock_brk_result = 0x00402000ULL;
static uint64_t mock_msr_fs_base;
static uint64_t mock_msr_gs_base;
static uint64_t mock_msr_kernel_gs_base;
static bool mock_rng_ready = true;
static bool mock_rng_fill_ok = true;
#define TEST_MSR_FS_BASE 0xC0000100U
#define TEST_MSR_GS_BASE 0xC0000101U
#define TEST_MSR_KERNEL_GS_BASE 0xC0000102U

uint64_t nexus_linux_test_read_msr(uint32_t msr) {
    if (msr == TEST_MSR_FS_BASE) return mock_msr_fs_base;
    if (msr == TEST_MSR_GS_BASE) return mock_msr_gs_base;
    if (msr == TEST_MSR_KERNEL_GS_BASE) return mock_msr_kernel_gs_base;
    return 0U;
}
void nexus_linux_test_write_msr(uint32_t msr, uint64_t value) {
    if (msr == TEST_MSR_FS_BASE) mock_msr_fs_base = value;
    else if (msr == TEST_MSR_GS_BASE) mock_msr_gs_base = value;
    else if (msr == TEST_MSR_KERNEL_GS_BASE)
        mock_msr_kernel_gs_base = value;
}

bool nexus_rng_available(void) { return mock_rng_ready; }
bool nexus_rng_fill(void *output, size_t length) {
    if (!mock_rng_fill_ok || output == NULL) return false;
    memset(output, 0x5A, length);
    return true;
}
static int32_t mock_yields;
static int64_t mock_ticks = 12345;
static uint64_t mock_monotonic_ns = 123450000000ULL;
volatile uint64_t usermode_exit_status;
volatile bool usermode_exit_seen;

int64_t usermode_sys_write_count(uint64_t descriptor,
                                 uint64_t address, uint64_t length) {
    mock_write_fd = descriptor;
    mock_write_buffer = address;
    mock_write_length = length;
    return (int64_t)length;
}
int64_t usermode_sys_read(uint64_t descriptor, uint64_t address,
                          uint64_t length) {
    mock_read_fd = descriptor;
    mock_read_buffer = address;
    mock_read_length = length;
    return (int64_t)length;
}
int64_t usermode_sys_pread64(uint64_t descriptor, uint64_t address,
                             uint64_t length, uint64_t offset) {
    mock_pread_args[0] = descriptor; mock_pread_args[1] = address;
    mock_pread_args[2] = length; mock_pread_args[3] = offset;
    return (int64_t)length;
}
int64_t usermode_sys_readv(uint64_t descriptor, uint64_t iov,
                           uint64_t count) {
    mock_readv_args[0] = descriptor; mock_readv_args[1] = iov;
    mock_readv_args[2] = count; return 19;
}
int64_t usermode_sys_writev(uint64_t descriptor, uint64_t iov,
                            uint64_t count) {
    mock_writev_args[0] = descriptor; mock_writev_args[1] = iov;
    mock_writev_args[2] = count; return 23;
}
int64_t usermode_sys_dup(uint64_t old_descriptor) {
    mock_dup_args[0] = old_descriptor; return 4;
}
int64_t usermode_sys_dup2(uint64_t old_descriptor, uint64_t new_descriptor,
                          bool close_on_exec, bool same_is_success) {
    mock_dup_args[0] = old_descriptor; mock_dup_args[1] = new_descriptor;
    mock_dup_args[2] = (close_on_exec ? 1U : 0U) |
                       (same_is_success ? 2U : 0U);
    return (int64_t)new_descriptor;
}
int64_t usermode_sys_open(uint64_t path) {
    mock_open_path = path;
    return 9;
}
int64_t usermode_sys_open_flags(uint64_t path, bool close_on_exec) {
    mock_open_path = path;
    mock_open_cloexec = close_on_exec;
    return 9;
}
int64_t usermode_sys_open_directory(uint64_t path, bool close_on_exec) {
    mock_open_path = path;
    mock_open_cloexec = close_on_exec;
    mock_open_directory = true;
    return 10;
}
int64_t usermode_sys_fcntl(uint64_t descriptor, uint64_t command,
                           uint64_t argument) {
    mock_fcntl_fd = descriptor;
    mock_fcntl_command = command;
    mock_fcntl_argument = argument;
    return 37;
}
int64_t usermode_sys_close(uint64_t descriptor) {
    mock_close_fd = descriptor;
    return 0;
}
int64_t usermode_sys_getdents64(uint64_t descriptor,
                               uint64_t buffer, uint64_t count) {
    mock_getdents_args[0] = descriptor;
    mock_getdents_args[1] = buffer;
    mock_getdents_args[2] = count;
    return 88;
}

int64_t usermode_sys_fstat(uint64_t descriptor, uint64_t user_stat) {
    mock_fstat_fd = descriptor;
    mock_fstat_buffer = user_stat;
    return 0;
}
int64_t usermode_sys_lseek(uint64_t descriptor, uint64_t offset,
                           uint64_t whence) {
    mock_seek_fd = descriptor;
    mock_seek_offset = offset;
    mock_seek_whence = whence;
    return 123;
}
int64_t usermode_sys_nanosleep(uint64_t request, uint64_t remainder) {
    mock_sleep_request = request;
    mock_sleep_remainder = remainder;
    return 0;
}

int64_t usermode_sys_getcwd(uint64_t buffer, uint64_t size) {
    mock_getcwd_buffer = buffer;
    mock_getcwd_size = size;
    return (int64_t)buffer;
}
int64_t usermode_sys_access(uint64_t path, uint64_t mode) {
    mock_access_path = path;
    mock_access_mode = mode;
    return 0;
}
int64_t usermode_sys_newfstatat(uint64_t directory_fd,
                                uint64_t path, uint64_t stat_buffer,
                                uint64_t flags) {
    mock_statat_dirfd = directory_fd;
    mock_statat_path = path;
    mock_statat_buffer = stat_buffer;
    mock_statat_flags = flags;
    return 0;
}
int64_t usermode_sys_statx(uint64_t directory_fd,
                           uint64_t path, uint64_t flags,
                           uint64_t mask, uint64_t stat_buffer) {
    mock_statx_args[0] = directory_fd; mock_statx_args[1] = path;
    mock_statx_args[2] = flags; mock_statx_args[3] = mask;
    mock_statx_args[4] = stat_buffer;
    return 29;
}
int64_t usermode_sys_clock_ticks(void) { return mock_ticks; }
uint64_t timer_monotonic_ns(void) { return mock_monotonic_ns; }

int64_t nexus_linux_vm_mmap(uint64_t address, uint64_t length,
                            uint64_t protection, uint64_t flags,
                            uint64_t descriptor, uint64_t offset) {
    mock_vm_args[0] = address; mock_vm_args[1] = length;
    mock_vm_args[2] = protection; mock_vm_args[3] = flags;
    mock_vm_args[4] = descriptor; mock_vm_args[5] = offset;
    return mock_vm_result;
}
int64_t usermode_sys_mmap_file(uint64_t descriptor,
                               uint64_t file_offset,
                               uint64_t address, uint64_t length) {
    mock_file_map_args[0] = descriptor;
    mock_file_map_args[1] = file_offset;
    mock_file_map_args[2] = address;
    mock_file_map_args[3] = length;
    return mock_file_map_result;
}
int64_t nexus_linux_vm_munmap(uint64_t address, uint64_t length) {
    mock_vm_args[0] = address; mock_vm_args[1] = length;
    ++mock_unmap_calls;
    return 0;
}
int64_t nexus_linux_vm_mprotect(uint64_t address, uint64_t length,
                                uint64_t protection) {
    mock_vm_args[0] = address; mock_vm_args[1] = length;
    mock_vm_args[2] = protection;
    return mock_protect_result;
}
uint64_t nexus_linux_vm_brk(uint64_t requested) {
    mock_brk_request = requested;
    return mock_brk_result;
}
uint32_t process_current_pid(void) { return mock_pid; }

bool nexus_linux_socket_is_fd(uint64_t descriptor) {
    return mock_socket_active && descriptor >= NEXUS_LINUX_SOCKET_FD_BASE &&
           descriptor < NEXUS_LINUX_SOCKET_FD_BASE + NEXUS_LINUX_SOCKET_MAX;
}
int64_t nexus_linux_socket_create(uint64_t domain, uint64_t type,
                                  uint64_t protocol) {
    mock_socket_args[0] = domain; mock_socket_args[1] = type;
    mock_socket_args[2] = protocol; mock_socket_active = true;
    return (int64_t)NEXUS_LINUX_SOCKET_FD_BASE;
}
int64_t nexus_linux_socket_connect(uint64_t fd, uint64_t address,
                                   uint64_t length) {
    mock_socket_args[0] = fd; mock_socket_args[1] = address;
    mock_socket_args[2] = length; return 41;
}
int64_t nexus_linux_socket_bind(uint64_t fd, uint64_t address,
                                uint64_t length) {
    mock_socket_args[0] = fd; mock_socket_args[1] = address;
    mock_socket_args[2] = length; return 40;
}
int64_t nexus_linux_socket_send(uint64_t fd, uint64_t buffer,
                                uint64_t length, uint64_t flags) {
    mock_socket_args[0] = fd; mock_socket_args[1] = buffer;
    mock_socket_args[2] = length; mock_socket_args[3] = flags; return 42;
}
int64_t nexus_linux_socket_recv(uint64_t fd, uint64_t buffer,
                                uint64_t length, uint64_t flags) {
    mock_socket_args[0] = fd; mock_socket_args[1] = buffer;
    mock_socket_args[2] = length; mock_socket_args[3] = flags; return 43;
}
int64_t nexus_linux_socket_readv(uint64_t fd, uint64_t iov,
                                 uint64_t count) {
    mock_socket_args[0] = fd; mock_socket_args[1] = iov;
    mock_socket_args[2] = count; return 44;
}
int64_t nexus_linux_socket_writev(uint64_t fd, uint64_t iov,
                                  uint64_t count) {
    mock_socket_args[0] = fd; mock_socket_args[1] = iov;
    mock_socket_args[2] = count; return 45;
}
int64_t nexus_linux_socket_sendto(uint64_t fd, uint64_t buffer,
                                  uint64_t length, uint64_t flags,
                                  uint64_t address, uint64_t address_length) {
    mock_socket_args[0] = fd; mock_socket_args[1] = buffer;
    mock_socket_args[2] = length; mock_socket_args[3] = flags;
    mock_socket_args[4] = address; mock_socket_args[5] = address_length;
    return 46;
}
int64_t nexus_linux_socket_recvfrom(uint64_t fd, uint64_t buffer,
                                    uint64_t length, uint64_t flags,
                                    uint64_t address, uint64_t address_length) {
    mock_socket_args[0] = fd; mock_socket_args[1] = buffer;
    mock_socket_args[2] = length; mock_socket_args[3] = flags;
    mock_socket_args[4] = address; mock_socket_args[5] = address_length;
    return 47;
}
int64_t nexus_linux_socket_close(uint64_t fd) {
    mock_socket_args[0] = fd; mock_socket_active = false; return 48;
}
int64_t nexus_linux_socket_dup(uint64_t fd) {
    mock_socket_args[0] = fd; return 12;
}
int64_t nexus_linux_socket_dup2(uint64_t old_fd, uint64_t new_fd,
                                bool cloexec, bool same_is_success) {
    mock_socket_args[0] = old_fd; mock_socket_args[1] = new_fd;
    mock_socket_args[2] = (cloexec ? 1U : 0U) |
                          (same_is_success ? 2U : 0U);
    return (int64_t)new_fd;
}
int64_t nexus_linux_socket_fcntl(uint64_t fd, uint64_t command,
                                 uint64_t argument) {
    mock_socket_args[0] = fd; mock_socket_args[1] = command;
    mock_socket_args[2] = argument; return 49;
}
int64_t nexus_linux_socket_fstat(uint64_t fd, uint64_t stat_buffer) {
    mock_socket_args[0] = fd; mock_socket_args[1] = stat_buffer; return 50;
}
int64_t nexus_linux_socket_getsockopt(uint64_t fd, uint64_t level,
                                      uint64_t option, uint64_t value,
                                      uint64_t length) {
    mock_socket_args[0] = fd; mock_socket_args[1] = level;
    mock_socket_args[2] = option; mock_socket_args[3] = value;
    mock_socket_args[4] = length; return 51;
}
int64_t nexus_linux_socket_setsockopt(uint64_t fd, uint64_t level,
                                      uint64_t option, uint64_t value,
                                      uint64_t length) {
    mock_socket_args[0] = fd; mock_socket_args[1] = level;
    mock_socket_args[2] = option; mock_socket_args[3] = value;
    mock_socket_args[4] = length; return 52;
}
void nexus_linux_socket_process_remove(uint32_t pid) { (void)pid; }
void scheduler_yield(void) { ++mock_yields; }
bool paging_user_range_writable(uint64_t destination, size_t length) {
    mock_writable_address = destination;
    return mock_writable_allowed && destination != 0U &&
           length == sizeof(uint32_t);
}
bool paging_copy_to_user(uint64_t destination,
                         const void *source, size_t length) {
    if (destination == 0U || source == NULL) return false;
    memcpy((void *)(uintptr_t)destination, source, length);
    return true;
}
void nexus_linux_syscall_entry(void) {}
void nexus_user_return(void) {}

static struct nexus_linux_syscall_frame make_frame(uint64_t number) {
    struct nexus_linux_syscall_frame frame = {0};
    frame.rax = number;
    frame.rcx = 0x400100U;
    return frame;
}

static void test_unsupported_calls_fail_with_enosys(void) {
    struct nexus_linux_syscall_frame frame = make_frame(999U);
    assert(nexus_linux_syscall_dispatch(&frame) == -NEXUS_LINUX_ENOSYS);
    frame.rcx = NEXUS_LINUX_USER_TOP;
    assert(nexus_linux_syscall_dispatch(&frame) == -NEXUS_LINUX_EFAULT);
}

static void test_write_is_fd_checked_and_partial(void) {
    struct nexus_linux_syscall_frame frame = make_frame(
        NEXUS_LINUX_SYS_WRITE);
    frame.rdi = 1U;
    frame.rsi = 0x12345000U;
    frame.rdx = 200U;
    assert(nexus_linux_syscall_dispatch(&frame) == 128);
    assert(mock_write_fd == 1U);
    assert(mock_write_buffer == 0x12345000U);
    assert(mock_write_length == 128U);

    frame.rdi = 2U;
    frame.rdx = 17U;
    assert(nexus_linux_syscall_dispatch(&frame) == 17);
    assert(mock_write_fd == 2U && mock_write_length == 17U);

    frame.rdi = 3U;
    assert(nexus_linux_syscall_dispatch(&frame) == -NEXUS_LINUX_EBADF);
}

static void test_read_openat_and_close_dispatch(void) {
    struct nexus_linux_syscall_frame frame = make_frame(
        NEXUS_LINUX_SYS_READ);
    frame.rdi = 9U;
    frame.rsi = 0x300000U;
    frame.rdx = 72U;
    assert(nexus_linux_syscall_dispatch(&frame) == 72);
    assert(mock_read_fd == 9U && mock_read_buffer == 0x300000U &&
           mock_read_length == 72U);

    frame = make_frame(NEXUS_LINUX_SYS_OPENAT);
    frame.rdi = (uint64_t)(int64_t)-100;
    frame.rsi = 0x500000U;
    frame.rdx = 0U;
    frame.r10 = 0U;
    assert(nexus_linux_syscall_dispatch(&frame) == 9);
    assert(mock_open_path == 0x500000U);
    assert(!mock_open_cloexec);
    frame.rdx = 0x80000U; /* O_CLOEXEC */
    assert(nexus_linux_syscall_dispatch(&frame) == 9);
    assert(mock_open_cloexec);
    frame.rdx = 0x80000U | 0x800U; /* Unsupported O_NONBLOCK. */
    assert(nexus_linux_syscall_dispatch(&frame) == -NEXUS_LINUX_EINVAL);
    frame.rdx = 0U;
    frame.rdi = (uint64_t)(int64_t)-100;
    frame.rsi = 0x500100U;
    frame.rdx = 0x10000U | 0x80000U; /* O_DIRECTORY | O_CLOEXEC */
    assert(nexus_linux_syscall_dispatch(&frame) == 10);
    assert(mock_open_directory && mock_open_cloexec);
    mock_open_directory = false;
    frame.rdx = 0U;
    frame.rdi = 5U;
    assert(nexus_linux_syscall_dispatch(&frame) == -NEXUS_LINUX_EINVAL);

    frame = make_frame(NEXUS_LINUX_SYS_CLOSE);
    frame.rdi = 9U;
    assert(nexus_linux_syscall_dispatch(&frame) == 0);
    assert(mock_close_fd == 9U);
}

static void test_getpid_yield_uname_and_monotonic_clock(void) {
    struct nexus_linux_syscall_frame frame = make_frame(
        NEXUS_LINUX_SYS_GETPID);
    assert(nexus_linux_syscall_dispatch(&frame) == 71);
    frame.rax = NEXUS_LINUX_SYS_SCHED_YIELD;
    assert(nexus_linux_syscall_dispatch(&frame) == 0);
    assert(mock_yields == 1);

    struct nexus_linux_syscall_frame uname_frame =
        make_frame(NEXUS_LINUX_SYS_UNAME);
    struct {
        char sysname[65], nodename[65], release[65];
        char version[65], machine[65], domainname[65];
    } uname_value;
    uname_frame.rdi = (uint64_t)(uintptr_t)&uname_value;
    assert(nexus_linux_syscall_dispatch(&uname_frame) == 0);
    assert(strcmp(uname_value.sysname, "Nexus") == 0);
    assert(strcmp(uname_value.machine, "x86_64") == 0);

    struct nexus_linux_syscall_frame clock_frame =
        make_frame(NEXUS_LINUX_SYS_CLOCK_GETTIME);
    struct { int64_t seconds; int64_t nanoseconds; } ts;
    clock_frame.rdi = 1U; /* CLOCK_MONOTONIC */
    clock_frame.rsi = (uint64_t)(uintptr_t)&ts;
    assert(nexus_linux_syscall_dispatch(&clock_frame) == 0);
    assert(ts.seconds == 123 && ts.nanoseconds == 450000000);
    mock_monotonic_ns = 9876543210ULL;
    assert(nexus_linux_syscall_dispatch(&clock_frame) == 0);
    assert(ts.seconds == 9 && ts.nanoseconds == 876543210);
    clock_frame.rdi = 0U; /* CLOCK_REALTIME is intentionally not advertised. */
    assert(nexus_linux_syscall_dispatch(&clock_frame) ==
           -NEXUS_LINUX_EINVAL);
}

static void test_gettid_and_set_tid_address_lifecycle(void) {
    struct nexus_linux_syscall_frame frame =
        make_frame(NEXUS_LINUX_SYS_GETTID);
    assert(nexus_linux_syscall_dispatch(&frame) == 71);

    uint32_t clear_on_exit = 0xAABBCCDDU;
    frame = make_frame(NEXUS_LINUX_SYS_SET_TID_ADDRESS);
    frame.rdi = (uint64_t)(uintptr_t)&clear_on_exit;
    mock_writable_allowed = true;
    assert(nexus_linux_syscall_dispatch(&frame) == 71);
    assert(mock_writable_address == frame.rdi);
    assert(clear_on_exit == 0xAABBCCDDU);

    frame = make_frame(NEXUS_LINUX_SYS_EXIT);
    frame.rdi = 19U;
    usermode_exit_seen = false;
    assert(nexus_linux_syscall_dispatch(&frame) ==
           NEXUS_LINUX_SYSCALL_EXIT_RETURN);
    assert(clear_on_exit == 0U);
    assert(usermode_exit_status == 19U);

    /* Invalid clear-child-tid pointers must not be retained. */
    frame = make_frame(NEXUS_LINUX_SYS_SET_TID_ADDRESS);
    frame.rdi = 0x700000U;
    mock_writable_allowed = false;
    assert(nexus_linux_syscall_dispatch(&frame) ==
           -NEXUS_LINUX_EFAULT);
    mock_writable_allowed = true;

    /* A null pointer unregisters clear-child-tid but still returns the TID. */
    frame.rdi = 0U;
    assert(nexus_linux_syscall_dispatch(&frame) == 71);
    frame = make_frame(NEXUS_LINUX_SYS_EXIT_GROUP);
    frame.rdi = 23U;
    assert(nexus_linux_syscall_dispatch(&frame) ==
           NEXUS_LINUX_SYSCALL_EXIT_RETURN);
    assert(usermode_exit_status == 23U);
}
static void test_linux_memory_syscalls_forward_linux_registers(void) {
    struct nexus_linux_syscall_frame frame =
        make_frame(NEXUS_LINUX_SYS_MMAP);
    frame.rdi = 0x100000000ULL;
    frame.rsi = 0x3000U;
    frame.rdx = 3U;
    frame.r10 = 0x22U;
    frame.r8 = UINT64_MAX;
    frame.r9 = 0x2000U;
    assert(nexus_linux_syscall_dispatch(&frame) == mock_vm_result);
    assert(mock_vm_args[0] == frame.rdi && mock_vm_args[1] == frame.rsi &&
           mock_vm_args[2] == frame.rdx && mock_vm_args[3] == frame.r10 &&
           mock_vm_args[4] == frame.r8 && mock_vm_args[5] == frame.r9);

    frame = make_frame(NEXUS_LINUX_SYS_MPROTECT);
    frame.rdi = 0x1000000000ULL;
    frame.rsi = 0x2000U;
    frame.rdx = 1U;
    assert(nexus_linux_syscall_dispatch(&frame) == 0);
    assert(mock_vm_args[0] == frame.rdi &&
           mock_vm_args[1] == frame.rsi && mock_vm_args[2] == frame.rdx);

    frame = make_frame(NEXUS_LINUX_SYS_MUNMAP);
    frame.rdi = 0x1000000000ULL;
    frame.rsi = 0x4000U;
    assert(nexus_linux_syscall_dispatch(&frame) == 0);
    assert(mock_vm_args[0] == frame.rdi && mock_vm_args[1] == frame.rsi);

    frame = make_frame(NEXUS_LINUX_SYS_BRK);
    frame.rdi = 0x00403000U;
    assert((uint64_t)nexus_linux_syscall_dispatch(&frame) == mock_brk_result);
    assert(mock_brk_request == frame.rdi);
}

static void test_linux_getcwd_access_and_newfstatat_dispatch(void) {
    struct nexus_linux_syscall_frame frame =
        make_frame(NEXUS_LINUX_SYS_GETCWD);
    frame.rdi = 0x730000U;
    frame.rsi = 64U;
    assert(nexus_linux_syscall_dispatch(&frame) == 0x730000);
    assert(mock_getcwd_buffer == frame.rdi &&
           mock_getcwd_size == frame.rsi);

    frame = make_frame(NEXUS_LINUX_SYS_ACCESS);
    frame.rdi = 0x740000U;
    frame.rsi = 4U; /* R_OK */
    assert(nexus_linux_syscall_dispatch(&frame) == 0);
    assert(mock_access_path == frame.rdi && mock_access_mode == 4U);

    frame = make_frame(NEXUS_LINUX_SYS_NEWFSTATAT);
    frame.rdi = (uint64_t)(int64_t)-100; /* AT_FDCWD */
    frame.rsi = 0x750000U;
    frame.rdx = 0x760000U;
    frame.r10 = 0U;
    assert(nexus_linux_syscall_dispatch(&frame) == 0);
    assert(mock_statat_dirfd == frame.rdi &&
           mock_statat_path == frame.rsi &&
           mock_statat_buffer == frame.rdx &&
           mock_statat_flags == 0U);
}

static void test_linux_fstat_lseek_and_nanosleep_dispatch(void) {
    struct nexus_linux_syscall_frame frame =
        make_frame(NEXUS_LINUX_SYS_FSTAT);
    frame.rdi = 7U;
    frame.rsi = 0x700000U;
    assert(nexus_linux_syscall_dispatch(&frame) == 0);
    assert(mock_fstat_fd == 7U && mock_fstat_buffer == 0x700000U);

    frame = make_frame(NEXUS_LINUX_SYS_LSEEK);
    frame.rdi = 8U;
    frame.rsi = (uint64_t)(int64_t)-16;
    frame.rdx = 1U;
    assert(nexus_linux_syscall_dispatch(&frame) == 123);
    assert(mock_seek_fd == 8U && mock_seek_offset == frame.rsi &&
           mock_seek_whence == 1U);

    frame = make_frame(NEXUS_LINUX_SYS_NANOSLEEP);
    frame.rdi = 0x710000U;
    frame.rsi = 0x720000U;
    assert(nexus_linux_syscall_dispatch(&frame) == 0);
    assert(mock_sleep_request == 0x710000U &&
           mock_sleep_remainder == 0x720000U);
}

static void test_getrandom_is_hardware_gated_and_bounded(void) {
    uint8_t output[300];
    memset(output, 0, sizeof(output));
    struct nexus_linux_syscall_frame frame =
        make_frame(NEXUS_LINUX_SYS_GETRANDOM);
    frame.rdi = (uint64_t)(uintptr_t)output;
    frame.rsi = sizeof(output);
    frame.rdx = 0U;
    mock_rng_ready = true;
    mock_rng_fill_ok = true;
    assert(nexus_linux_syscall_dispatch(&frame) == 256);
    for (size_t i = 0U; i < 256U; ++i) assert(output[i] == 0x5AU);
    assert(output[256] == 0U);

    frame.rdx = 0x4U; /* Unknown flags must be rejected. */
    assert(nexus_linux_syscall_dispatch(&frame) ==
           -NEXUS_LINUX_EINVAL);
    frame.rdx = 0U;
    mock_rng_ready = false;
    assert(nexus_linux_syscall_dispatch(&frame) ==
           -NEXUS_LINUX_EAGAIN);
    mock_rng_ready = true;
    mock_rng_fill_ok = false;
    assert(nexus_linux_syscall_dispatch(&frame) ==
           -NEXUS_LINUX_EAGAIN);
    mock_rng_fill_ok = true;
}

static void test_linux_tcp_socket_syscall_dispatch(void) {
    mock_socket_active = false;
    struct nexus_linux_syscall_frame frame =
        make_frame(NEXUS_LINUX_SYS_SOCKET);
    frame.rdi = 2U; frame.rsi = 1U; frame.rdx = 6U;
    assert(nexus_linux_syscall_dispatch(&frame) ==
           (int64_t)NEXUS_LINUX_SOCKET_FD_BASE);
    assert(mock_socket_args[0] == 2U && mock_socket_args[1] == 1U &&
           mock_socket_args[2] == 6U);

    frame = make_frame(NEXUS_LINUX_SYS_BIND);
    frame.rdi = 11U; frame.rsi = 0x610000U; frame.rdx = 16U;
    assert(nexus_linux_syscall_dispatch(&frame) == 40);
    assert(mock_socket_args[0] == 11U &&
           mock_socket_args[1] == 0x610000U &&
           mock_socket_args[2] == 16U);

    frame = make_frame(NEXUS_LINUX_SYS_CONNECT);
    frame.rdi = 11U; frame.rsi = 0x610000U; frame.rdx = 16U;
    assert(nexus_linux_syscall_dispatch(&frame) == 41);
    assert(mock_socket_args[0] == 11U && mock_socket_args[1] == 0x610000U &&
           mock_socket_args[2] == 16U);

    frame = make_frame(NEXUS_LINUX_SYS_WRITE);
    frame.rdi = 11U; frame.rsi = 0x620000U; frame.rdx = 512U;
    assert(nexus_linux_syscall_dispatch(&frame) == 42);
    assert(mock_socket_args[0] == 11U && mock_socket_args[1] == 0x620000U &&
           mock_socket_args[2] == 512U);

    frame = make_frame(NEXUS_LINUX_SYS_READ);
    frame.rdi = 11U; frame.rsi = 0x630000U; frame.rdx = 128U;
    assert(nexus_linux_syscall_dispatch(&frame) == 43);
    assert(mock_socket_args[0] == 11U && mock_socket_args[3] == 0U);

    frame = make_frame(NEXUS_LINUX_SYS_PREAD64);
    frame.rdi = 11U; frame.rsi = 0x630000U;
    frame.rdx = 128U; frame.r10 = 0U;
    assert(nexus_linux_syscall_dispatch(&frame) == -29LL); /* ESPIPE */
    frame = make_frame(NEXUS_LINUX_SYS_LSEEK);
    frame.rdi = 11U; frame.rsi = 0U; frame.rdx = 0U;
    assert(nexus_linux_syscall_dispatch(&frame) == -29LL);

    frame = make_frame(NEXUS_LINUX_SYS_READV);
    frame.rdi = 11U; frame.rsi = 0x640000U; frame.rdx = 2U;
    assert(nexus_linux_syscall_dispatch(&frame) == 44);
    frame.rax = NEXUS_LINUX_SYS_WRITEV;
    assert(nexus_linux_syscall_dispatch(&frame) == 45);

    frame = make_frame(NEXUS_LINUX_SYS_SENDTO);
    frame.rdi = 11U; frame.rsi = 0x650000U;
    frame.rdx = 40U; frame.r10 = 0U;
    frame.r8 = 0x660000U; frame.r9 = 16U;
    assert(nexus_linux_syscall_dispatch(&frame) == 46);
    assert(mock_socket_args[4] == 0x660000U && mock_socket_args[5] == 16U);

    frame = make_frame(NEXUS_LINUX_SYS_RECVFROM);
    frame.rdi = 11U; frame.rsi = 0x650000U;
    frame.rdx = 40U; frame.r10 = 0U;
    frame.r8 = 0x660000U; frame.r9 = 0x670000U;
    assert(nexus_linux_syscall_dispatch(&frame) == 47);

    frame = make_frame(NEXUS_LINUX_SYS_GETSOCKOPT);
    frame.rdi = 11U; frame.rsi = 1U; frame.rdx = 4U;
    frame.r10 = 0x680000U; frame.r8 = 0x690000U;
    assert(nexus_linux_syscall_dispatch(&frame) == 51);

    frame = make_frame(NEXUS_LINUX_SYS_SETSOCKOPT);
    frame.rdi = 11U; frame.rsi = 1U; frame.rdx = 4U;
    frame.r10 = 0x680000U; frame.r8 = 4U;
    assert(nexus_linux_syscall_dispatch(&frame) == 52);

    frame = make_frame(NEXUS_LINUX_SYS_DUP);
    frame.rdi = 11U;
    assert(nexus_linux_syscall_dispatch(&frame) == 12);
    frame = make_frame(NEXUS_LINUX_SYS_DUP2);
    frame.rdi = 11U; frame.rsi = 12U;
    assert(nexus_linux_syscall_dispatch(&frame) == 12);
    frame = make_frame(NEXUS_LINUX_SYS_DUP3);
    frame.rdi = 11U; frame.rsi = 12U; frame.rdx = 0x80000U;
    assert(nexus_linux_syscall_dispatch(&frame) == 12);
    assert(mock_socket_args[2] == 1U);

    frame = make_frame(NEXUS_LINUX_SYS_FCNTL);
    frame.rdi = 11U; frame.rsi = 1U; frame.rdx = 0U;
    assert(nexus_linux_syscall_dispatch(&frame) == 49);
    frame = make_frame(NEXUS_LINUX_SYS_FSTAT);
    frame.rdi = 11U; frame.rsi = 0x6A0000U;
    assert(nexus_linux_syscall_dispatch(&frame) == 50);

    frame = make_frame(NEXUS_LINUX_SYS_CLOSE);
    frame.rdi = 11U;
    assert(nexus_linux_syscall_dispatch(&frame) == 48);
    assert(!mock_socket_active);
}
static void test_linux_getdents64_dispatch_registers(void) {
    struct nexus_linux_syscall_frame frame =
        make_frame(NEXUS_LINUX_SYS_GETDENTS64);
    frame.rdi = 3U;
    frame.rsi = 0x600000U;
    frame.rdx = 512U;
    mock_read_fd = 0U;
    assert(nexus_linux_syscall_dispatch(&frame) == 88);
    assert(mock_getdents_args[0] == 3U &&
           mock_getdents_args[1] == 0x600000U &&
           mock_getdents_args[2] == 512U);
}
static void test_linux_statx_dispatch_registers(void) {
    struct nexus_linux_syscall_frame frame =
        make_frame(NEXUS_LINUX_SYS_STATX);
    frame.rdi = (uint64_t)(int64_t)-100;
    frame.rsi = 0x510000U;
    frame.rdx = 0U;
    frame.r10 = 0x7FFU;
    frame.r8 = 0x520000U;
    assert(nexus_linux_syscall_dispatch(&frame) == 29);
    assert(mock_statx_args[0] == frame.rdi &&
           mock_statx_args[1] == frame.rsi &&
           mock_statx_args[2] == frame.rdx &&
           mock_statx_args[3] == frame.r10 &&
           mock_statx_args[4] == frame.r8);
}
static void test_linux_pread_vectored_io_and_dup_dispatch(void) {
    struct nexus_linux_syscall_frame frame =
        make_frame(NEXUS_LINUX_SYS_PREAD64);
    frame.rdi = 9U; frame.rsi = 0x500000U;
    frame.rdx = 128U; frame.r10 = 0x3000U;
    assert(nexus_linux_syscall_dispatch(&frame) == 128);
    assert(mock_pread_args[0] == 9U && mock_pread_args[1] == 0x500000U &&
           mock_pread_args[2] == 128U && mock_pread_args[3] == 0x3000U);

    frame = make_frame(NEXUS_LINUX_SYS_READV);
    frame.rdi = 9U; frame.rsi = 0x510000U; frame.rdx = 3U;
    assert(nexus_linux_syscall_dispatch(&frame) == 19);
    assert(mock_readv_args[0] == 9U && mock_readv_args[1] == 0x510000U &&
           mock_readv_args[2] == 3U);

    frame = make_frame(NEXUS_LINUX_SYS_WRITEV);
    frame.rdi = 1U; frame.rsi = 0x520000U; frame.rdx = 2U;
    assert(nexus_linux_syscall_dispatch(&frame) == 23);
    assert(mock_writev_args[0] == 1U && mock_writev_args[1] == 0x520000U &&
           mock_writev_args[2] == 2U);

    frame = make_frame(NEXUS_LINUX_SYS_DUP);
    frame.rdi = 9U;
    assert(nexus_linux_syscall_dispatch(&frame) == 4);
    assert(mock_dup_args[0] == 9U);

    frame = make_frame(NEXUS_LINUX_SYS_DUP2);
    frame.rdi = 9U; frame.rsi = 6U;
    assert(nexus_linux_syscall_dispatch(&frame) == 6);
    assert(mock_dup_args[0] == 9U && mock_dup_args[1] == 6U &&
           mock_dup_args[2] == 2U);

    frame = make_frame(NEXUS_LINUX_SYS_DUP3);
    frame.rdi = 9U; frame.rsi = 7U; frame.rdx = 0x80000U;
    assert(nexus_linux_syscall_dispatch(&frame) == 7);
    assert(mock_dup_args[2] == 1U);
    frame.rdx = 0x800U;
    assert(nexus_linux_syscall_dispatch(&frame) == -NEXUS_LINUX_EINVAL);
}
static void test_linux_fcntl_dispatch(void) {
    struct nexus_linux_syscall_frame frame =
        make_frame(NEXUS_LINUX_SYS_FCNTL);
    frame.rdi = 9U;
    frame.rsi = 1U; /* F_GETFD */
    frame.rdx = 0U;
    assert(nexus_linux_syscall_dispatch(&frame) == 37);
    assert(mock_fcntl_fd == 9U && mock_fcntl_command == 1U);
    frame.rsi = 2U; /* F_SETFD */
    frame.rdx = 1U;
    assert(nexus_linux_syscall_dispatch(&frame) == 37);
    assert(mock_fcntl_argument == 1U);
    frame.rsi = 0U; /* F_DUPFD */
    frame.rdx = 4U;
    assert(nexus_linux_syscall_dispatch(&frame) == 37);
    assert(mock_fcntl_command == 0U && mock_fcntl_argument == 4U);
}

static void test_linux_file_private_mmap_and_rollback(void) {
    const uint64_t mapped_address = 0x1000000000ULL;
    struct nexus_linux_syscall_frame frame =
        make_frame(NEXUS_LINUX_SYS_MMAP);
    frame.rdi = 0x100000000ULL;
    frame.rsi = 0x2500U;
    frame.rdx = 5U; /* PROT_READ | PROT_EXEC */
    frame.r10 = 0x02U; /* MAP_PRIVATE, not MAP_ANONYMOUS */
    frame.r8 = 7U;
    frame.r9 = 0x3000U;
    mock_vm_result = (int64_t)mapped_address;
    mock_file_map_result = (int64_t)frame.rsi;
    mock_protect_result = 0;
    mock_unmap_calls = 0U;

    assert(nexus_linux_syscall_dispatch(&frame) ==
           (int64_t)mapped_address);
    assert(mock_vm_args[0] == mapped_address);
    assert(mock_vm_args[1] == frame.rsi);
    assert(mock_vm_args[2] == 5U); /* final mprotect */
    assert(mock_file_map_args[0] == frame.r8);
    assert(mock_file_map_args[1] == frame.r9);
    assert(mock_file_map_args[2] == mapped_address);
    assert(mock_file_map_args[3] == frame.rsi);

    /* File copy errors free the temporary anonymous mapping. */
    mock_file_map_result = -NEXUS_LINUX_EIO;
    const uint32_t unmaps_before_copy_failure = mock_unmap_calls;
    assert(nexus_linux_syscall_dispatch(&frame) == -NEXUS_LINUX_EIO);
    assert(mock_unmap_calls == unmaps_before_copy_failure + 1U);

    /* Final protection errors also release the temporary mapping. */
    mock_file_map_result = (int64_t)frame.rsi;
    mock_protect_result = -NEXUS_LINUX_EINVAL;
    const uint32_t unmaps_before_protect_failure = mock_unmap_calls;
    assert(nexus_linux_syscall_dispatch(&frame) == -NEXUS_LINUX_EINVAL);
    assert(mock_unmap_calls == unmaps_before_protect_failure + 1U);
    mock_protect_result = 0;

    /* Unaligned offsets and unsupported shared mappings are rejected. */
    frame.r9 = 0x3001U;
    assert(nexus_linux_syscall_dispatch(&frame) ==
           -NEXUS_LINUX_EINVAL);
    frame.r9 = 0x3000U;
    frame.r10 = 0x01U; /* MAP_SHARED */
    assert(nexus_linux_syscall_dispatch(&frame) ==
           -NEXUS_LINUX_EINVAL);

    /* The anonymous path still preserves the exact original Linux args. */
    frame.r10 = 0x22U; /* MAP_PRIVATE | MAP_ANONYMOUS */
    frame.r8 = UINT64_MAX;
    frame.r9 = 0U;
    assert(nexus_linux_syscall_dispatch(&frame) ==
           (int64_t)mapped_address);
    assert(mock_vm_args[0] == frame.rdi &&
           mock_vm_args[1] == frame.rsi &&
           mock_vm_args[2] == frame.rdx &&
           mock_vm_args[3] == frame.r10 &&
           mock_vm_args[4] == frame.r8 &&
           mock_vm_args[5] == frame.r9);
}
static void test_arch_prctl_fs_and_gs_thread_bases(void) {
    struct nexus_linux_syscall_frame frame =
        make_frame(NEXUS_LINUX_SYS_ARCH_PRCTL);
    const uint64_t fs = 0x0000000070001000ULL;
    const uint64_t gs = 0x0000000070002000ULL;

    frame.rdi = 0x1002U; /* ARCH_SET_FS */
    frame.rsi = fs;
    assert(nexus_linux_syscall_dispatch(&frame) == 0);
    assert(mock_msr_fs_base == fs);

    uint64_t output = 0U;
    frame.rdi = 0x1003U; /* ARCH_GET_FS */
    frame.rsi = (uint64_t)(uintptr_t)&output;
    assert(nexus_linux_syscall_dispatch(&frame) == 0);
    assert(output == fs);

    frame.rdi = 0x1001U; /* ARCH_SET_GS */
    frame.rsi = gs;
    assert(nexus_linux_syscall_dispatch(&frame) == 0);
    assert(mock_msr_kernel_gs_base == gs);

    output = 0U;
    frame.rdi = 0x1004U; /* ARCH_GET_GS */
    frame.rsi = (uint64_t)(uintptr_t)&output;
    assert(nexus_linux_syscall_dispatch(&frame) == 0);
    assert(output == gs);

    frame.rdi = 0x1002U;
    frame.rsi = NEXUS_LINUX_USER_TOP;
    assert(nexus_linux_syscall_dispatch(&frame) ==
           -NEXUS_LINUX_EINVAL);
    frame.rdi = 0x77U;
    assert(nexus_linux_syscall_dispatch(&frame) ==
           -NEXUS_LINUX_EINVAL);
}

static void test_exit_uses_kernel_return_sentinel(void) {
    struct nexus_linux_syscall_frame frame = make_frame(
        NEXUS_LINUX_SYS_EXIT);
    frame.rdi = 42U;
    usermode_exit_seen = false;
    usermode_exit_status = UINT64_MAX;
    assert(nexus_linux_syscall_dispatch(&frame) ==
           NEXUS_LINUX_SYSCALL_EXIT_RETURN);
    assert(usermode_exit_seen && usermode_exit_status == 42U);

    frame.rax = NEXUS_LINUX_SYS_EXIT_GROUP;
    frame.rdi = 7U;
    assert(nexus_linux_syscall_dispatch(&frame) ==
           NEXUS_LINUX_SYSCALL_EXIT_RETURN);
    assert(usermode_exit_status == 7U);
}

int main(void) {
    test_unsupported_calls_fail_with_enosys();
    test_write_is_fd_checked_and_partial();
    test_read_openat_and_close_dispatch();
    test_getpid_yield_uname_and_monotonic_clock();
    test_gettid_and_set_tid_address_lifecycle();
    test_linux_memory_syscalls_forward_linux_registers();
    test_linux_fcntl_dispatch();
    test_linux_tcp_socket_syscall_dispatch();
    test_linux_getdents64_dispatch_registers();
    test_linux_statx_dispatch_registers();
    test_linux_pread_vectored_io_and_dup_dispatch();
    test_linux_file_private_mmap_and_rollback();
    test_arch_prctl_fs_and_gs_thread_bases();
    test_getrandom_is_hardware_gated_and_bounded();
    test_linux_fstat_lseek_and_nanosleep_dispatch();
    test_linux_getcwd_access_and_newfstatat_dispatch();
    test_exit_uses_kernel_return_sentinel();
    puts("NEXUS LINUX X86-64 SYSCALL ABI TESTS PASSED");
    return 0;
}
