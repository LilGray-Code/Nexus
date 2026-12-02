#ifndef NEXUS_LINUX_SYSCALL_H
#define NEXUS_LINUX_SYSCALL_H

#include <stdbool.h>
#include <stdint.h>

/*
 * Linux x86-64 syscall ABI compatibility entry.
 *
 * This is a deliberately small initial compatibility surface, separate from
 * the Nexus int 0x80 ABI. Unsupported Linux calls return -ENOSYS.
 */

#define NEXUS_LINUX_SYS_SOCKET       41U
#define NEXUS_LINUX_SYS_CONNECT      42U
#define NEXUS_LINUX_SYS_BIND         49U
#define NEXUS_LINUX_SYS_SENDTO       44U
#define NEXUS_LINUX_SYS_RECVFROM     45U
#define NEXUS_LINUX_SYS_GETSOCKOPT   55U
#define NEXUS_LINUX_SYS_SETSOCKOPT   54U
#define NEXUS_LINUX_SYS_READ          0U
#define NEXUS_LINUX_SYS_WRITE         1U
#define NEXUS_LINUX_SYS_PREAD64      17U
#define NEXUS_LINUX_SYS_READV        19U
#define NEXUS_LINUX_SYS_WRITEV       20U
#define NEXUS_LINUX_SYS_GETDENTS64  217U
#define NEXUS_LINUX_SYS_DUP          32U
#define NEXUS_LINUX_SYS_DUP2         33U
#define NEXUS_LINUX_SYS_CLOSE         3U
#define NEXUS_LINUX_SYS_FCNTL        72U
#define NEXUS_LINUX_SYS_FSTAT         5U
#define NEXUS_LINUX_SYS_ACCESS       21U
#define NEXUS_LINUX_SYS_GETCWD       79U
#define NEXUS_LINUX_SYS_LSEEK         8U
#define NEXUS_LINUX_SYS_NANOSLEEP    35U
#define NEXUS_LINUX_SYS_MMAP          9U
#define NEXUS_LINUX_SYS_MPROTECT     10U
#define NEXUS_LINUX_SYS_MUNMAP       11U
#define NEXUS_LINUX_SYS_BRK          12U
#define NEXUS_LINUX_SYS_SCHED_YIELD  24U
#define NEXUS_LINUX_SYS_GETPID       39U
#define NEXUS_LINUX_SYS_GETTID      186U
#define NEXUS_LINUX_SYS_UNAME        63U
#define NEXUS_LINUX_SYS_ARCH_PRCTL  158U
#define NEXUS_LINUX_SYS_GETRANDOM   318U
#define NEXUS_LINUX_SYS_FUTEX       202U
#define NEXUS_LINUX_SYS_CLOCK_GETTIME 228U
#define NEXUS_LINUX_SYS_EXIT        60U
#define NEXUS_LINUX_SYS_EXIT_GROUP 231U
#define NEXUS_LINUX_SYS_OPENAT      257U
#define NEXUS_LINUX_SYS_NEWFSTATAT  262U
#define NEXUS_LINUX_SYS_STATX       332U
#define NEXUS_LINUX_SYS_SET_TID_ADDRESS 218U
#define NEXUS_LINUX_SYS_DUP3        292U
#define NEXUS_LINUX_SYS_SET_ROBUST_LIST 273U

#define NEXUS_LINUX_EBADF   9LL
#define NEXUS_LINUX_EIO     5LL
#define NEXUS_LINUX_ENOENT  2LL
#define NEXUS_LINUX_EACCES 13LL
#define NEXUS_LINUX_ERANGE 34LL
#define NEXUS_LINUX_EFAULT 14LL
#define NEXUS_LINUX_EAGAIN 11LL
#define NEXUS_LINUX_EINVAL 22LL
#define NEXUS_LINUX_ENOSYS 38LL

/* Outside Linux's reserved -1..-4095 errno return range. */
#define NEXUS_LINUX_SYSCALL_EXIT_RETURN (-4096LL)
#define NEXUS_LINUX_USER_TOP 0x0000800000000000ULL

struct nexus_linux_syscall_frame {
    uint64_t r15;
    uint64_t r14;
    uint64_t r13;
    uint64_t r12;
    uint64_t rbp;
    uint64_t rbx;
    uint64_t r9;
    uint64_t r8;
    uint64_t r10;
    uint64_t rdx;
    uint64_t rsi;
    uint64_t rdi;
    uint64_t rax;
    uint64_t rcx;
    uint64_t r11;
};

_Static_assert(sizeof(struct nexus_linux_syscall_frame) == 15U * 8U,
               "Linux syscall entry frame layout mismatch");

bool nexus_linux_syscall_init(void);
bool nexus_linux_syscall_available(void);
uint64_t nexus_linux_syscall_get_kernel_stack(void);
bool nexus_linux_syscall_set_kernel_stack(uint64_t stack_top);
/* Isolate user FS/GS base state around each foreground ring-3 process. */
void nexus_linux_user_context_begin(void);
void nexus_linux_user_context_end(void);

/* Host-testable dispatch body used by the SYSCALL fast-entry assembly. */
int64_t nexus_linux_syscall_dispatch(
    const struct nexus_linux_syscall_frame *frame);

#ifdef NEXUS_LINUX_SYSCALL_HOST_TEST
uint64_t nexus_linux_test_read_msr(uint32_t msr);
void nexus_linux_test_write_msr(uint32_t msr, uint64_t value);
#endif

#endif
