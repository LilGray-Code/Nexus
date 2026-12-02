#include "linux_syscall.h"
#include "linux_vm.h"
#include "linux_socket.h"

#include "paging.h"
#include "process.h"
#include "random.h"
#include "scheduler.h"
#include "timer.h"
#include "usermode.h"

#include <stddef.h>
#include <stdint.h>

#define IA32_EFER_MSR       0xC0000080U
#define IA32_STAR_MSR       0xC0000081U
#define IA32_FS_BASE_MSR    0xC0000100U
#define IA32_KERNEL_GS_MSR  0xC0000102U
#define IA32_LSTAR_MSR      0xC0000082U
#define IA32_FMASK_MSR      0xC0000084U
#define IA32_GS_BASE_MSR    0xC0000101U
#define IA32_KERNEL_GS_MSR  0xC0000102U
#define IA32_EFER_SCE       (1ULL << 0)
#define CPUID_EXTENDED_MAX  0x80000000U
#define CPUID_EXTENDED_FEATURES 0x80000001U
#define CPUID_SYSCALL_BIT   (1U << 11)
#define RFLAGS_TF           (1ULL << 8)
#define RFLAGS_IF           (1ULL << 9)
#define RFLAGS_DF           (1ULL << 10)
#define RFLAGS_NT           (1ULL << 14)
#define RFLAGS_AC           (1ULL << 18)

struct nexus_linux_syscall_cpu_state {
    uint64_t kernel_stack_top;
    uint64_t user_stack_pointer;
} __attribute__((aligned(16)));

_Static_assert(offsetof(struct nexus_linux_syscall_cpu_state,
                        kernel_stack_top) == 0U,
               "SYSCALL kernel stack offset changed");
_Static_assert(offsetof(struct nexus_linux_syscall_cpu_state,
                        user_stack_pointer) == 8U,
               "SYSCALL user stack offset changed");

struct nexus_linux_timespec {
    int64_t seconds;
    int64_t nanoseconds;
};

struct nexus_linux_utsname {
    char sysname[65];
    char nodename[65];
    char release[65];
    char version[65];
    char machine[65];
    char domainname[65];
};

static struct nexus_linux_syscall_cpu_state bsp_syscall_state
    __attribute__((aligned(16)));
static bool syscall_ready;
static bool user_context_active;
static uint64_t saved_user_fs_base;
static uint64_t saved_kernel_gs_base;
/* One Linux thread per Nexus process in the current execution model. */
static uint64_t clear_child_tid_address;

extern void nexus_linux_syscall_entry(void);
extern void nexus_user_return(void);
extern volatile uint64_t usermode_exit_status;
extern volatile bool usermode_exit_seen;

static void cpuid(uint32_t leaf, uint32_t subleaf,
                  uint32_t *a, uint32_t *b,
                  uint32_t *c, uint32_t *d) {
    uint32_t eax = leaf;
    uint32_t ebx = 0U;
    uint32_t ecx = subleaf;
    uint32_t edx = 0U;
    __asm__ volatile ("cpuid"
                      : "+a"(eax), "+b"(ebx), "+c"(ecx), "+d"(edx));
    if (a != NULL) *a = eax;
    if (b != NULL) *b = ebx;
    if (c != NULL) *c = ecx;
    if (d != NULL) *d = edx;
}

#ifdef NEXUS_LINUX_SYSCALL_HOST_TEST
static uint64_t read_msr(uint32_t msr) {
    return nexus_linux_test_read_msr(msr);
}
static void write_msr(uint32_t msr, uint64_t value) {
    nexus_linux_test_write_msr(msr, value);
}
#else
static uint64_t read_msr(uint32_t msr) {
    uint32_t low = 0U;
    uint32_t high = 0U;
    __asm__ volatile ("rdmsr"
                      : "=a"(low), "=d"(high)
                      : "c"(msr));
    return ((uint64_t)high << 32) | low;
}

static void write_msr(uint32_t msr, uint64_t value) {
    const uint32_t low = (uint32_t)value;
    const uint32_t high = (uint32_t)(value >> 32);
    __asm__ volatile ("wrmsr" : :
                      "c"(msr), "a"(low), "d"(high) : "memory");
}

#endif

static bool cpu_supports_syscall(void) {
    uint32_t maximum = 0U;
    cpuid(CPUID_EXTENDED_MAX, 0U, &maximum, NULL, NULL, NULL);
    if (maximum < CPUID_EXTENDED_FEATURES) return false;
    uint32_t features = 0U;
    cpuid(CPUID_EXTENDED_FEATURES, 0U,
          NULL, NULL, NULL, &features);
    return (features & CPUID_SYSCALL_BIT) != 0U;
}

bool nexus_linux_syscall_init(void) {
    if (syscall_ready) return true;
    if (!cpu_supports_syscall()) return false;

    bsp_syscall_state = (struct nexus_linux_syscall_cpu_state){0};

    /*
     * Selectors match Nexus GDT layout:
     *   SYSCALL enters with CS=0x08, SS=0x10.
     *   SYSRET returns with CS=0x23, SS=0x1B.
     */
    const uint64_t star =
        ((uint64_t)0x10U << 48) | ((uint64_t)0x08U << 32);
    const uint64_t fmask =
        RFLAGS_TF | RFLAGS_IF | RFLAGS_DF | RFLAGS_NT | RFLAGS_AC;

    write_msr(IA32_GS_BASE_MSR, 0U);
    write_msr(IA32_KERNEL_GS_MSR,
              (uint64_t)(uintptr_t)&bsp_syscall_state);
    write_msr(IA32_STAR_MSR, star);
    write_msr(IA32_LSTAR_MSR,
              (uint64_t)(uintptr_t)nexus_linux_syscall_entry);
    write_msr(IA32_FMASK_MSR, fmask);
    write_msr(IA32_EFER_MSR,
              read_msr(IA32_EFER_MSR) | IA32_EFER_SCE);

    syscall_ready = true;
    return true;
}

bool nexus_linux_syscall_available(void) {
    return syscall_ready;
}

void nexus_linux_user_context_begin(void) {
    if (!syscall_ready || user_context_active) return;
    clear_child_tid_address = 0U;
    saved_user_fs_base = read_msr(IA32_FS_BASE_MSR);
    saved_kernel_gs_base = read_msr(IA32_GS_BASE_MSR);
    write_msr(IA32_FS_BASE_MSR, 0U);
    write_msr(IA32_GS_BASE_MSR, 0U);
    user_context_active = true;
}

void nexus_linux_user_context_end(void) {
    if (!user_context_active) return;
    /*
     * The Linux exit trampoline has already swapgs'd back to the kernel GS
     * swap partner. Restore the pre-entry active GS_BASE and FS_BASE without
     * touching the kernel syscall-state pointer in IA32_KERNEL_GS_BASE.
     */
    write_msr(IA32_FS_BASE_MSR, saved_user_fs_base);
    write_msr(IA32_GS_BASE_MSR, saved_kernel_gs_base);
    user_context_active = false;
}

uint64_t nexus_linux_syscall_get_kernel_stack(void) {
    return syscall_ready ? bsp_syscall_state.kernel_stack_top : 0U;
}

bool nexus_linux_syscall_set_kernel_stack(uint64_t stack_top) {
    if (!syscall_ready ||
        (stack_top != 0U && (stack_top & 0x0FU) != 0U))
        return false;
    bsp_syscall_state.kernel_stack_top = stack_top;
    return true;
}



#define LINUX_GRND_NONBLOCK 0x1U
#define LINUX_GRND_RANDOM   0x2U
#define LINUX_GETRANDOM_MAX 256U

static int64_t linux_sys_getrandom(uint64_t user_buffer,
                                   uint64_t length, uint64_t flags) {
    static uint8_t staging[LINUX_GETRANDOM_MAX];
    if ((flags & ~(uint64_t)(LINUX_GRND_NONBLOCK |
                             LINUX_GRND_RANDOM)) != 0U)
        return -NEXUS_LINUX_EINVAL;
    if (length == 0U) return 0;
    if (!nexus_rng_available()) return -NEXUS_LINUX_EAGAIN;

    const size_t amount = length > sizeof(staging)
        ? sizeof(staging) : (size_t)length;
    if (!nexus_rng_fill(staging, amount)) {
        volatile uint8_t *wipe = staging;
        for (size_t i = 0U; i < sizeof(staging); ++i) wipe[i] = 0U;
        return -NEXUS_LINUX_EAGAIN;
    }

    const bool copied = paging_copy_to_user(user_buffer, staging, amount);
    volatile uint8_t *wipe = staging;
    for (size_t i = 0U; i < sizeof(staging); ++i) wipe[i] = 0U;
    return copied ? (int64_t)amount : -NEXUS_LINUX_EFAULT;
}

#define LINUX_ARCH_SET_GS 0x1001U
#define LINUX_ARCH_SET_FS 0x1002U
#define LINUX_ARCH_GET_FS 0x1003U
#define LINUX_ARCH_GET_GS 0x1004U

static int64_t linux_sys_arch_prctl(uint64_t operation,
                                    uint64_t user_address) {
    if (operation == LINUX_ARCH_SET_FS || operation == LINUX_ARCH_SET_GS) {
        if (user_address >= NEXUS_LINUX_USER_TOP)
            return -NEXUS_LINUX_EINVAL;
        if (operation == LINUX_ARCH_SET_FS)
            write_msr(IA32_FS_BASE_MSR, user_address);
        else
            /* After swapgs, KERNEL_GS_BASE is the process's user GS value. */
            write_msr(IA32_KERNEL_GS_MSR, user_address);
        return 0;
    }

    uint64_t value = 0U;
    if (operation == LINUX_ARCH_GET_FS)
        value = read_msr(IA32_FS_BASE_MSR);
    else if (operation == LINUX_ARCH_GET_GS)
        value = read_msr(IA32_KERNEL_GS_MSR);
    else
        return -NEXUS_LINUX_EINVAL;

    return paging_copy_to_user(user_address, &value, sizeof(value))
        ? 0 : -NEXUS_LINUX_EFAULT;
}

static int64_t linux_sys_set_tid_address(uint64_t user_address) {
    if (user_address != 0U &&
        !paging_user_range_writable(user_address, sizeof(uint32_t)))
        return -NEXUS_LINUX_EFAULT;
    const uint32_t tid = process_current_pid();
    if (tid == 0U) return -3LL;
    clear_child_tid_address = user_address;
    return (int64_t)tid;
}

static void linux_sys_clear_child_tid(void) {
    if (clear_child_tid_address == 0U) return;
    const uint32_t zero = 0U;
    (void)paging_copy_to_user(clear_child_tid_address, &zero, sizeof(zero));
    clear_child_tid_address = 0U;
}

static int64_t linux_sys_uname(uint64_t user_buffer) {
    const struct nexus_linux_utsname value = {
        .sysname = "Nexus",
        .nodename = "nexus",
        .release = "0.1",
        .version = "Nexus custom x86-64 kernel",
        .machine = "x86_64",
        .domainname = "(none)"
    };
    return paging_copy_to_user(user_buffer, &value, sizeof(value))
        ? 0 : -NEXUS_LINUX_EFAULT;
}

static int64_t linux_sys_clock_gettime(uint64_t clock_id,
                                       uint64_t user_timespec) {
    /* CLOCK_MONOTONIC is supported; wall-clock/RTC discipline is separate. */
    if (clock_id != 1U) return -NEXUS_LINUX_EINVAL;
    const uint64_t now_ns = timer_monotonic_ns();
    const struct nexus_linux_timespec value = {
        .seconds = (int64_t)(now_ns / 1000000000ULL),
        .nanoseconds = (int64_t)(now_ns % 1000000000ULL)
    };
    return paging_copy_to_user(user_timespec, &value, sizeof(value))
        ? 0 : -NEXUS_LINUX_EFAULT;
}

int64_t nexus_linux_syscall_dispatch(
    const struct nexus_linux_syscall_frame *frame) {
    if (frame == NULL || frame->rcx >= NEXUS_LINUX_USER_TOP)
        return -NEXUS_LINUX_EFAULT;

    switch ((uint32_t)frame->rax) {
        case NEXUS_LINUX_SYS_MMAP: {
            const uint64_t protection = frame->rdx;
            const uint64_t flags = frame->r10;
            const uint64_t known_protection = 0x7U;
            const uint64_t known_mmap_flags =
                NEXUS_LINUX_MAP_PRIVATE | NEXUS_LINUX_MAP_ANONYMOUS |
                NEXUS_LINUX_MAP_NORESERVE;
            if ((protection & ~known_protection) != 0U ||
                (protection & 0x6U) == 0x6U ||
                (flags & ~known_mmap_flags) != 0U)
                return -NEXUS_LINUX_EINVAL;

            /* Anonymous mappings keep the strict fd=-1, offset=0 contract. */
            if ((flags & NEXUS_LINUX_MAP_ANONYMOUS) != 0U)
                return nexus_linux_vm_mmap(
                    frame->rdi, frame->rsi, protection, flags,
                    frame->r8, frame->r9);

            /*
             * File-backed MAP_PRIVATE is an eager private snapshot. We first
             * allocate zeroed RW pages, copy exactly the requested bytes from
             * a read-only VFS descriptor without changing its file offset,
             * then apply final W^X protection. No shared page cache, mmap
             * beyond EOF, fixed mappings, or demand paging is implied.
             */
            if ((flags & NEXUS_LINUX_MAP_PRIVATE) == 0U ||
                frame->r9 % 4096U != 0U)
                return -NEXUS_LINUX_EINVAL;

            const uint64_t temporary_flags =
                NEXUS_LINUX_MAP_PRIVATE | NEXUS_LINUX_MAP_ANONYMOUS |
                (flags & NEXUS_LINUX_MAP_NORESERVE);
            const int64_t mapping = nexus_linux_vm_mmap(
                frame->rdi, frame->rsi,
                NEXUS_LINUX_PROT_READ | NEXUS_LINUX_PROT_WRITE,
                temporary_flags, UINT64_MAX, 0U);
            if (mapping < 0) return mapping;

            const int64_t copied = usermode_sys_mmap_file(
                frame->r8, frame->r9, (uint64_t)mapping, frame->rsi);
            if (copied < 0 || (uint64_t)copied != frame->rsi) {
                (void)nexus_linux_vm_munmap((uint64_t)mapping, frame->rsi);
                return copied < 0 ? copied : -NEXUS_LINUX_EIO;
            }

            const int64_t protected = nexus_linux_vm_mprotect(
                (uint64_t)mapping, frame->rsi, protection);
            if (protected < 0) {
                (void)nexus_linux_vm_munmap((uint64_t)mapping, frame->rsi);
                return protected;
            }
            return mapping;
        }

        case NEXUS_LINUX_SYS_MPROTECT:
            return nexus_linux_vm_mprotect(frame->rdi, frame->rsi,
                                           frame->rdx);

        case NEXUS_LINUX_SYS_MUNMAP:
            return nexus_linux_vm_munmap(frame->rdi, frame->rsi);

        case NEXUS_LINUX_SYS_BRK:
            return (int64_t)nexus_linux_vm_brk(frame->rdi);

        case NEXUS_LINUX_SYS_READ:
            return nexus_linux_socket_is_fd(frame->rdi)
                ? nexus_linux_socket_recv(frame->rdi, frame->rsi,
                                           frame->rdx, 0U)
                : usermode_sys_read(frame->rdi, frame->rsi, frame->rdx);

        case NEXUS_LINUX_SYS_GETDENTS64:
            return usermode_sys_getdents64(
                frame->rdi, frame->rsi, frame->rdx);

        case NEXUS_LINUX_SYS_PREAD64:
            return nexus_linux_socket_is_fd(frame->rdi)
                ? -29LL /* ESPIPE */
                : usermode_sys_pread64(
                    frame->rdi, frame->rsi, frame->rdx, frame->r10);

        case NEXUS_LINUX_SYS_READV:
            return nexus_linux_socket_is_fd(frame->rdi)
                ? nexus_linux_socket_readv(frame->rdi, frame->rsi, frame->rdx)
                : usermode_sys_readv(frame->rdi, frame->rsi, frame->rdx);

        case NEXUS_LINUX_SYS_WRITEV:
            return nexus_linux_socket_is_fd(frame->rdi)
                ? nexus_linux_socket_writev(frame->rdi, frame->rsi, frame->rdx)
                : usermode_sys_writev(frame->rdi, frame->rsi, frame->rdx);

        case NEXUS_LINUX_SYS_DUP:
            return nexus_linux_socket_is_fd(frame->rdi)
                ? nexus_linux_socket_dup(frame->rdi)
                : usermode_sys_dup(frame->rdi);

        case NEXUS_LINUX_SYS_DUP2:
            return nexus_linux_socket_is_fd(frame->rdi)
                ? nexus_linux_socket_dup2(frame->rdi, frame->rsi,
                                          false, true)
                : usermode_sys_dup2(frame->rdi, frame->rsi, false, true);

        case NEXUS_LINUX_SYS_DUP3:
            if ((frame->rdx & ~0x80000ULL) != 0U)
                return -NEXUS_LINUX_EINVAL;
            return nexus_linux_socket_is_fd(frame->rdi)
                ? nexus_linux_socket_dup2(frame->rdi, frame->rsi,
                    (frame->rdx & 0x80000ULL) != 0U, false)
                : usermode_sys_dup2(frame->rdi, frame->rsi,
                    (frame->rdx & 0x80000ULL) != 0U, false);

        case NEXUS_LINUX_SYS_WRITE: {
            if (nexus_linux_socket_is_fd(frame->rdi))
                return nexus_linux_socket_send(frame->rdi, frame->rsi,
                                               frame->rdx, 0U);
            if (frame->rdi != 1U && frame->rdi != 2U)
                return -NEXUS_LINUX_EBADF;
            /* Linux write permits partial progress; cap one kernel copy. */
            const uint64_t length = frame->rdx > 128U ? 128U : frame->rdx;
            return usermode_sys_write_count(frame->rdi, frame->rsi, length);
        }

        case NEXUS_LINUX_SYS_CLOSE:
            return nexus_linux_socket_is_fd(frame->rdi)
                ? nexus_linux_socket_close(frame->rdi)
                : usermode_sys_close(frame->rdi);
        case NEXUS_LINUX_SYS_FCNTL:
            return nexus_linux_socket_is_fd(frame->rdi)
                ? nexus_linux_socket_fcntl(frame->rdi, frame->rsi, frame->rdx)
                : usermode_sys_fcntl(frame->rdi, frame->rsi, frame->rdx);


        case NEXUS_LINUX_SYS_FSTAT:
            return nexus_linux_socket_is_fd(frame->rdi)
                ? nexus_linux_socket_fstat(frame->rdi, frame->rsi)
                : usermode_sys_fstat(frame->rdi, frame->rsi);

        case NEXUS_LINUX_SYS_GETCWD:
            return usermode_sys_getcwd(frame->rdi, frame->rsi);

        case NEXUS_LINUX_SYS_ACCESS:
            return usermode_sys_access(frame->rdi, frame->rsi);

        case NEXUS_LINUX_SYS_NEWFSTATAT:
            return usermode_sys_newfstatat(frame->rdi, frame->rsi,
                                           frame->rdx, frame->r10);

        case NEXUS_LINUX_SYS_STATX:
            return usermode_sys_statx(frame->rdi, frame->rsi,
                                      frame->rdx, frame->r10, frame->r8);

        case NEXUS_LINUX_SYS_LSEEK:
            return nexus_linux_socket_is_fd(frame->rdi)
                ? -29LL /* ESPIPE */
                : usermode_sys_lseek(frame->rdi, frame->rsi, frame->rdx);

        case NEXUS_LINUX_SYS_NANOSLEEP:
            return usermode_sys_nanosleep(frame->rdi, frame->rsi);

        case NEXUS_LINUX_SYS_SOCKET:
            return nexus_linux_socket_create(frame->rdi, frame->rsi,
                                             frame->rdx);

        case NEXUS_LINUX_SYS_CONNECT:
            return nexus_linux_socket_connect(frame->rdi, frame->rsi,
                                               frame->rdx);

        case NEXUS_LINUX_SYS_BIND:
            return nexus_linux_socket_bind(frame->rdi, frame->rsi,
                                           frame->rdx);

        case NEXUS_LINUX_SYS_SENDTO:
            return nexus_linux_socket_sendto(frame->rdi, frame->rsi,
                frame->rdx, frame->r10, frame->r8, frame->r9);

        case NEXUS_LINUX_SYS_RECVFROM:
            return nexus_linux_socket_recvfrom(frame->rdi, frame->rsi,
                frame->rdx, frame->r10, frame->r8, frame->r9);

        case NEXUS_LINUX_SYS_GETSOCKOPT:
            return nexus_linux_socket_getsockopt(frame->rdi, frame->rsi,
                frame->rdx, frame->r10, frame->r8);

        case NEXUS_LINUX_SYS_SETSOCKOPT:
            return nexus_linux_socket_setsockopt(frame->rdi, frame->rsi,
                frame->rdx, frame->r10, frame->r8);

        case NEXUS_LINUX_SYS_OPENAT: {
            /*
             * The first directory-handle implementation accepts "." only;
             * leaf-file reads support the current directory root.
             */
            if ((int64_t)frame->rdi != -100LL || frame->r10 != 0U ||
                (frame->rdx & ~(0x80000ULL | 0x10000ULL)) != 0U)
                return -NEXUS_LINUX_EINVAL;
            if ((frame->rdx & 0x10000ULL) != 0U)
                return usermode_sys_open_directory(
                    frame->rsi, (frame->rdx & 0x80000ULL) != 0U);
            return usermode_sys_open_flags(
                frame->rsi, (frame->rdx & 0x80000ULL) != 0U);
        }

        case NEXUS_LINUX_SYS_SCHED_YIELD:
            scheduler_yield();
            return 0;

        case NEXUS_LINUX_SYS_GETPID: {
            const uint32_t pid = process_current_pid();
            return pid == 0U ? -3LL : (int64_t)pid;
        }

        case NEXUS_LINUX_SYS_GETTID: {
            /* Threads are not schedulable yet, so each process has one TID. */
            const uint32_t tid = process_current_pid();
            return tid == 0U ? -3LL : (int64_t)tid;
        }

        case NEXUS_LINUX_SYS_SET_TID_ADDRESS:
            return linux_sys_set_tid_address(frame->rdi);

        case NEXUS_LINUX_SYS_ARCH_PRCTL:
            return linux_sys_arch_prctl(frame->rdi, frame->rsi);
        case NEXUS_LINUX_SYS_GETRANDOM:
            return linux_sys_getrandom(frame->rdi, frame->rsi, frame->rdx);

        case NEXUS_LINUX_SYS_UNAME:
            return linux_sys_uname(frame->rdi);

        case NEXUS_LINUX_SYS_CLOCK_GETTIME:
            return linux_sys_clock_gettime(frame->rdi, frame->rsi);

        case NEXUS_LINUX_SYS_EXIT:
        case NEXUS_LINUX_SYS_EXIT_GROUP:
            linux_sys_clear_child_tid();
            usermode_exit_status = frame->rdi;
            usermode_exit_seen = true;
            return NEXUS_LINUX_SYSCALL_EXIT_RETURN;

        default:
            /*
             * mmap/brk/futex/arch_prctl/thread setup, dynamic linking, sockets,
             * and the rest of the Linux ABI are intentionally not emulated by
             * returning success. Runtime probes must see the real ENOSYS gap.
             */
            return -NEXUS_LINUX_ENOSYS;
    }
}
