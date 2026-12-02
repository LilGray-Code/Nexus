#include "linux_syscall.h"
#include "linux_vm.h"

#include "paging.h"
#include "process.h"
#include "scheduler.h"
#include "usermode.h"

#include <stddef.h>
#include <stdint.h>

#define IA32_EFER_MSR       0xC0000080U
#define IA32_STAR_MSR       0xC0000081U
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
    const int64_t ticks = usermode_sys_clock_ticks();
    if (ticks < 0) return ticks;
    const struct nexus_linux_timespec value = {
        .seconds = ticks / 100,
        .nanoseconds = (ticks % 100) * 10000000LL
    };
    return paging_copy_to_user(user_timespec, &value, sizeof(value))
        ? 0 : -NEXUS_LINUX_EFAULT;
}

int64_t nexus_linux_syscall_dispatch(
    const struct nexus_linux_syscall_frame *frame) {
    if (frame == NULL || frame->rcx >= NEXUS_LINUX_USER_TOP)
        return -NEXUS_LINUX_EFAULT;

    switch ((uint32_t)frame->rax) {
        case NEXUS_LINUX_SYS_MMAP:
            return nexus_linux_vm_mmap(frame->rdi, frame->rsi, frame->rdx,
                                       frame->r10, frame->r8, frame->r9);

        case NEXUS_LINUX_SYS_MPROTECT:
            return nexus_linux_vm_mprotect(frame->rdi, frame->rsi,
                                           frame->rdx);

        case NEXUS_LINUX_SYS_MUNMAP:
            return nexus_linux_vm_munmap(frame->rdi, frame->rsi);

        case NEXUS_LINUX_SYS_BRK:
            return (int64_t)nexus_linux_vm_brk(frame->rdi);

        case NEXUS_LINUX_SYS_READ:
            return usermode_sys_read(
                frame->rdi, frame->rsi, frame->rdx);

        case NEXUS_LINUX_SYS_WRITE: {
            if (frame->rdi != 1U && frame->rdi != 2U)
                return -NEXUS_LINUX_EBADF;
            /* Linux write permits partial progress; cap one kernel copy. */
            const uint64_t length = frame->rdx > 128U ? 128U : frame->rdx;
            return usermode_sys_write_count(frame->rdi, frame->rsi, length);
        }

        case NEXUS_LINUX_SYS_CLOSE:
            return usermode_sys_close(frame->rdi);

        case NEXUS_LINUX_SYS_OPENAT:
            /* Initial root-only O_RDONLY subset: openat(AT_FDCWD, leaf, 0, 0). */
            if ((int64_t)frame->rdi != -100LL ||
                frame->rdx != 0U || frame->r10 != 0U)
                return -NEXUS_LINUX_EINVAL;
            return usermode_sys_open(frame->rsi);

        case NEXUS_LINUX_SYS_SCHED_YIELD:
            scheduler_yield();
            return 0;

        case NEXUS_LINUX_SYS_GETPID: {
            const uint32_t pid = process_current_pid();
            return pid == 0U ? -3LL : (int64_t)pid;
        }

        case NEXUS_LINUX_SYS_UNAME:
            return linux_sys_uname(frame->rdi);

        case NEXUS_LINUX_SYS_CLOCK_GETTIME:
            return linux_sys_clock_gettime(frame->rdi, frame->rsi);

        case NEXUS_LINUX_SYS_EXIT:
        case NEXUS_LINUX_SYS_EXIT_GROUP:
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
