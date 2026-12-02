#include "scheduler.h"
#include "usermode.h"
#include "gaming_runtime.h"
#include "linux_syscall.h"

#include "elf64.h"
#include "ac97.h"
#include "cpu.h"
#include "smp.h"
#include "fpu.h"
#include "gdt.h"
#include "graphics.h"
#include "input.h"
#include "nexus/app.h"
#include "paging.h"
#include "process.h"
#include "serial.h"
#include "syscall.h"
#include "timer.h"
#include "vfs.h"
#include "virtio_gpu.h"
#include "xhci.h"

#include <stddef.h>
#include <stdint.h>

#define USER_CODE_VA 0x00400000ULL
#define USER_EXIT_STATUS 42U
#define TEST_ELF_FILE_CAPACITY 8192U
#define USERMODE_FILE_SLOTS 8U
#define USERMODE_FD_BASE 3U

static uint8_t audio_staging[NEXUS_AC97_MAX_BYTES];

struct nexus_linux_iovec {
    uint64_t base;
    uint64_t length;
};
#define NEXUS_LINUX_IOV_MAX 16U

struct test_elf_header {
    uint8_t ident[16];
    uint16_t type;
    uint16_t machine;
    uint32_t version;
    uint64_t entry;
    uint64_t program_header_offset;
    uint64_t section_header_offset;
    uint32_t flags;
    uint16_t header_size;
    uint16_t program_header_entry_size;
    uint16_t program_header_count;
    uint16_t section_header_entry_size;
    uint16_t section_header_count;
    uint16_t section_name_index;
} __attribute__((packed));

struct test_elf_program_header {
    uint32_t type;
    uint32_t flags;
    uint64_t offset;
    uint64_t virtual_address;
    uint64_t physical_address;
    uint64_t file_size;
    uint64_t memory_size;
    uint64_t alignment;
} __attribute__((packed));

uint64_t usermode_saved_cr3;
uintptr_t usermode_saved_rsp;
volatile uint64_t usermode_exit_status = UINT64_MAX;
volatile bool usermode_exit_seen;
volatile bool usermode_write_rejected;

extern void nexus_enter_user(uint64_t root_physical,
                             uint64_t entry_point,
                             uint64_t stack_pointer,
                             uint64_t kernel_stack_top);

/*
 * Linux descriptors index a small process-local table. Descriptor slots map
 * to open-file descriptions so dup() aliases share the same VFS offset.
 */
static struct nexus_vfs_file usermode_files[USERMODE_FILE_SLOTS];
static bool usermode_description_used[USERMODE_FILE_SLOTS];
static bool usermode_descriptor_used[USERMODE_FILE_SLOTS];
static uint8_t usermode_descriptor_description[USERMODE_FILE_SLOTS];
static uint32_t usermode_descriptor_flags[USERMODE_FILE_SLOTS];
static bool usermode_description_is_directory[USERMODE_FILE_SLOTS];
static uint64_t usermode_directory_offsets[USERMODE_FILE_SLOTS];
static char usermode_directory_paths[USERMODE_FILE_SLOTS][NEXUS_VFS_NAME_MAX];

#define LINUX_FD_CLOEXEC 1U
#define LINUX_O_DIRECTORY 0x10000U
#define LINUX_F_DUPFD 0U
#define LINUX_F_GETFD 1U
#define LINUX_F_SETFD 2U
#define LINUX_F_GETFL 3U
#define LINUX_F_SETFL 4U
#define LINUX_F_DUPFD_CLOEXEC 1030U

static bool usermode_resolve_descriptor(uint64_t descriptor,
                                        size_t *descriptor_slot,
                                        size_t *description_slot) {
    if (descriptor < USERMODE_FD_BASE ||
        descriptor >= USERMODE_FD_BASE + USERMODE_FILE_SLOTS)
        return false;
    const size_t slot = (size_t)(descriptor - USERMODE_FD_BASE);
    if (!usermode_descriptor_used[slot]) return false;
    const size_t description = usermode_descriptor_description[slot];
    if (description >= USERMODE_FILE_SLOTS ||
        !usermode_description_used[description])
        return false;
    if (descriptor_slot != NULL) *descriptor_slot = slot;
    if (description_slot != NULL) *description_slot = description;
    return true;
}
static char usermode_output_buffer[NEXUS_USERMODE_OUTPUT_MAX];
static size_t usermode_output_length;
static bool usermode_output_truncated;

static void usermode_output_reset(void) {
    usermode_output_length = 0U;
    usermode_output_truncated = false;
    usermode_output_buffer[0] = '\0';
}

static void usermode_output_append(const char *data, size_t length) {
    if (data == NULL || length == 0U) return;
    const size_t available =
        sizeof(usermode_output_buffer) - 1U - usermode_output_length;
    const size_t amount = length < available ? length : available;
    for (size_t i = 0U; i < amount; ++i)
        usermode_output_buffer[usermode_output_length + i] = data[i];
    usermode_output_length += amount;
    usermode_output_buffer[usermode_output_length] = '\0';
    if (amount != length) usermode_output_truncated = true;
}

size_t usermode_console_output_copy(char *destination, size_t capacity,
                                    bool *truncated) {
    if (truncated != NULL) *truncated = usermode_output_truncated;
    if (destination == NULL || capacity == 0U) return 0U;
    size_t amount = usermode_output_length;
    if (amount >= capacity) amount = capacity - 1U;
    for (size_t i = 0U; i < amount; ++i)
        destination[i] = usermode_output_buffer[i];
    destination[amount] = '\0';
    if (truncated != NULL && amount < usermode_output_length)
        *truncated = true;
    return amount;
}
static uint8_t usermode_test_elf[TEST_ELF_FILE_CAPACITY]
    __attribute__((aligned(16)));

static const uint8_t test_program[] = {
    /* Unsupported syscall must return -ENOSYS, not hang the system. */
    0x48, 0xC7, 0xC0, 0x63, 0x00, 0x00, 0x00,
    0xCD, 0x80,
    0x48, 0x83, 0xF8, 0xDA, 0x74, 0x02, 0xEB, 0xFE,

    /* write(1, kernel_pointer, 1) must return -EFAULT. */
    0x48, 0xC7, 0xC0, 0x02, 0x00, 0x00, 0x00,
    0x48, 0xC7, 0xC7, 0x01, 0x00, 0x00, 0x00,
    0x48, 0xBE, 0x00, 0x00, 0x00, 0x00, 0x00, 0x80, 0xFF, 0xFF,
    0x48, 0xC7, 0xC2, 0x01, 0x00, 0x00, 0x00,
    0xCD, 0x80,
    0x48, 0x83, 0xF8, 0xF2, 0x74, 0x02, 0xEB, 0xFE,

    /* write(1, message, 15) must succeed. */
    0x48, 0xC7, 0xC0, 0x02, 0x00, 0x00, 0x00,
    0x48, 0xC7, 0xC7, 0x01, 0x00, 0x00, 0x00,
    0x48, 0xC7, 0xC6, 0x00, 0x00, 0x00, 0x00,
    0x48, 0xC7, 0xC2, 0x0F, 0x00, 0x00, 0x00,
    0xCD, 0x80,

    /* open("../NEXUS") must reject path traversal with -EINVAL. */
    0x48, 0xC7, 0xC0, 0x03, 0x00, 0x00, 0x00,
    0x48, 0xC7, 0xC7, 0x00, 0x00, 0x00, 0x00,
    0xCD, 0x80,
    0x48, 0x83, 0xF8, 0xEA, 0x74, 0x02, 0xEB, 0xFE,

    /* read(3, ..., 1) on an unused descriptor must return -EBADF. */
    0x48, 0xC7, 0xC0, 0x04, 0x00, 0x00, 0x00,
    0x48, 0xC7, 0xC7, 0x03, 0x00, 0x00, 0x00,
    0xCD, 0x80,
    0x48, 0x83, 0xF8, 0xF7, 0x74, 0x02, 0xEB, 0xFE,

    /* close(3) on an unused descriptor must return -EBADF. */
    0x48, 0xC7, 0xC0, 0x05, 0x00, 0x00, 0x00,
    0x48, 0xC7, 0xC7, 0x03, 0x00, 0x00, 0x00,
    0xCD, 0x80,
    0x48, 0x83, 0xF8, 0xF7, 0x74, 0x02, 0xEB, 0xFE,

    /* sleep_ticks(501) exceeds the five-second ABI limit: expect -EINVAL. */
    0x48, 0xC7, 0xC0, 0x0C, 0x00, 0x00, 0x00,
    0x48, 0xC7, 0xC7, 0xF5, 0x01, 0x00, 0x00,
    0xCD, 0x80,
    0x48, 0x83, 0xF8, 0xEA, 0x74, 0x02, 0xEB, 0xFE,

    /* sleep_ticks(0) is an immediate successful no-op. */
    0x48, 0xC7, 0xC0, 0x0C, 0x00, 0x00, 0x00,
    0x48, 0x31, 0xFF,
    0xCD, 0x80,
    0x48, 0x83, 0xF8, 0x00, 0x74, 0x02, 0xEB, 0xFE,

    /* sleep_ticks(1) must block this context and later resume it. */
    0x48, 0xC7, 0xC0, 0x0C, 0x00, 0x00, 0x00,
    0x48, 0xC7, 0xC7, 0x01, 0x00, 0x00, 0x00,
    0xCD, 0x80,
    0x48, 0x83, 0xF8, 0x00, 0x74, 0x02, 0xEB, 0xFE,

    /* Execute a small SSE2 round-trip before returning to the kernel. */
    0xB8, 0x2A, 0x00, 0x00, 0x00,             /* mov eax, 42 */
    0x66, 0x0F, 0x6E, 0xC0,                   /* movd eax, xmm0 */
    0x66, 0x0F, 0xEF, 0xC9,                   /* pxor xmm1, xmm1 */
    0x66, 0x0F, 0x7E, 0xC0,                   /* movd xmm0, eax */
    0x83, 0xF8, 0x2A,                         /* cmp eax, 42 */
    0x74, 0x02, 0xEB, 0xFE,                   /* jne spin */
    
    /* exit(42) */
    0x48, 0xC7, 0xC0, 0x01, 0x00, 0x00, 0x00,
    0x48, 0xC7, 0xC7, 0x2A, 0x00, 0x00, 0x00,
    0xCD, 0x80,
    0xEB, 0xFE
};

static const char test_message[] = "NEXUS USER MODE";
static const char test_invalid_path[] = "../NEXUS";
static const size_t test_message_immediate_offset = 75U;
static const size_t test_path_immediate_offset = 98U;

/*
 * Minimal Linux x86-64 ABI smoke program:
 *   - unknown syscall must return -ENOSYS;
 *   - write(1, "NEXUS LINUX ABI", 15) must return 15;
 *   - exit(42) must return to the kernel process runner.
 */
static const uint8_t linux_syscall_test_program[] = {
    0xB8, 0xE7, 0x03, 0x00, 0x00,
    0x0F, 0x05,
    0x48, 0x83, 0xF8, 0xDA,
    0x75, 0x2A,
    0xB8, 0x01, 0x00, 0x00, 0x00,
    0xBF, 0x01, 0x00, 0x00, 0x00,
    0x48, 0x8D, 0x35, 0x32, 0x00, 0x00, 0x00,
    0xBA, 0x0F, 0x00, 0x00, 0x00,
    0x0F, 0x05,
    0x48, 0x83, 0xF8, 0x0F,
    0x75, 0x0C,
    0xB8, 0x3C, 0x00, 0x00, 0x00,
    0xBF, 0x2A, 0x00, 0x00, 0x00,
    0x0F, 0x05,
    0xB8, 0x3C, 0x00, 0x00, 0x00,
    0xBF, 0x63, 0x00, 0x00, 0x00,
    0x0F, 0x05,
    0xEB, 0xFE
};
static const char linux_syscall_test_message[] = "NEXUS LINUX ABI";
static const size_t linux_syscall_test_message_offset = 80U;

static bool build_test_elf(size_t *file_size) {
    if (file_size == NULL) return false;

    for (size_t i = 0; i < sizeof(usermode_test_elf); ++i) {
        usermode_test_elf[i] = 0;
    }

    const size_t message_offset = sizeof(test_program);
    const size_t message_file_size = sizeof(test_message) - 1U;
    const size_t path_file_size = sizeof(test_invalid_path);
    const size_t path_offset = sizeof(test_program) + message_file_size;
    const size_t segment_file_size =
        sizeof(test_program) + message_file_size + path_file_size;
    const size_t segment_file_offset = 0x1000U;
    const size_t total_size = segment_file_offset + segment_file_size;
    if (total_size > sizeof(usermode_test_elf) ||
        test_message_immediate_offset + sizeof(uint32_t) >
            sizeof(test_program) ||
        test_path_immediate_offset + sizeof(uint32_t) >
            sizeof(test_program)) {
        return false;
    }

    struct test_elf_header *header =
        (struct test_elf_header *)(void *)usermode_test_elf;
    header->ident[0] = 0x7FU;
    header->ident[1] = 'E';
    header->ident[2] = 'L';
    header->ident[3] = 'F';
    header->ident[4] = 2U;
    header->ident[5] = 1U;
    header->ident[6] = 1U;
    header->type = 2U;       /* ET_EXEC */
    header->machine = 62U;    /* EM_X86_64 */
    header->version = 1U;
    header->entry = USER_CODE_VA;
    header->program_header_offset = sizeof(*header);
    header->header_size = sizeof(*header);
    header->program_header_entry_size =
        sizeof(struct test_elf_program_header);
    header->program_header_count = 1U;

    struct test_elf_program_header *program =
        (struct test_elf_program_header *)(void *)(
            usermode_test_elf + sizeof(*header));
    program->type = 1U;              /* PT_LOAD */
    program->flags = 0x5U;           /* PF_R | PF_X */
    program->offset = segment_file_offset;
    program->virtual_address = USER_CODE_VA;
    program->file_size = segment_file_size;
    program->memory_size = 4096U;    /* Include zero-fill coverage. */
    program->alignment = 4096U;

    for (size_t i = 0; i < sizeof(test_program); ++i) {
        usermode_test_elf[segment_file_offset + i] = test_program[i];
    }
    const uint32_t message_address =
        (uint32_t)(USER_CODE_VA + message_offset);
    for (size_t i = 0; i < sizeof(message_address); ++i) {
        usermode_test_elf[segment_file_offset +
                          test_message_immediate_offset + i] =
            (uint8_t)(message_address >> (i * 8U));
    }
    const uint32_t path_address = (uint32_t)(USER_CODE_VA + path_offset);
    for (size_t i = 0; i < sizeof(path_address); ++i) {
        usermode_test_elf[segment_file_offset +
                          test_path_immediate_offset + i] =
            (uint8_t)(path_address >> (i * 8U));
    }
    for (size_t i = 0; i < sizeof(test_message) - 1U; ++i) {
        usermode_test_elf[segment_file_offset + message_offset + i] =
            (uint8_t)test_message[i];
    }
    for (size_t i = 0; i < sizeof(test_invalid_path); ++i) {
        usermode_test_elf[segment_file_offset + path_offset + i] =
            (uint8_t)test_invalid_path[i];
    }

    *file_size = total_size;
    return true;
}


static bool build_linux_syscall_test_elf(size_t *file_size) {
    if (file_size == NULL ||
        sizeof(linux_syscall_test_program) >
            linux_syscall_test_message_offset ||
        sizeof(linux_syscall_test_message) - 1U >
            TEST_ELF_FILE_CAPACITY - 0x1000U -
                linux_syscall_test_message_offset)
        return false;

    for (size_t i = 0U; i < sizeof(usermode_test_elf); ++i)
        usermode_test_elf[i] = 0U;

    const size_t segment_file_offset = 0x1000U;
    const size_t message_size = sizeof(linux_syscall_test_message) - 1U;
    const size_t segment_file_size =
        linux_syscall_test_message_offset + message_size;
    const size_t total_size = segment_file_offset + segment_file_size;
    if (total_size > sizeof(usermode_test_elf)) return false;

    struct test_elf_header *header =
        (struct test_elf_header *)(void *)usermode_test_elf;
    header->ident[0] = 0x7FU;
    header->ident[1] = 'E';
    header->ident[2] = 'L';
    header->ident[3] = 'F';
    header->ident[4] = 2U;
    header->ident[5] = 1U;
    header->ident[6] = 1U;
    header->type = 2U;
    header->machine = 62U;
    header->version = 1U;
    header->entry = USER_CODE_VA;
    header->program_header_offset = sizeof(*header);
    header->header_size = sizeof(*header);
    header->program_header_entry_size =
        sizeof(struct test_elf_program_header);
    header->program_header_count = 1U;

    struct test_elf_program_header *program =
        (struct test_elf_program_header *)(void *)(
            usermode_test_elf + sizeof(*header));
    program->type = 1U;
    program->flags = 0x5U;
    program->offset = segment_file_offset;
    program->virtual_address = USER_CODE_VA;
    program->file_size = segment_file_size;
    program->memory_size = 4096U;
    program->alignment = 4096U;

    for (size_t i = 0U; i < sizeof(linux_syscall_test_program); ++i)
        usermode_test_elf[segment_file_offset + i] =
            linux_syscall_test_program[i];
    for (size_t i = 0U; i < message_size; ++i)
        usermode_test_elf[segment_file_offset +
            linux_syscall_test_message_offset + i] =
            (uint8_t)linux_syscall_test_message[i];

    *file_size = total_size;
    return true;
}

static void usermode_close_all_files(void) {
    /* Open-file descriptions are closed exactly once, even after dup(). */
    for (size_t i = 0U; i < USERMODE_FILE_SLOTS; ++i) {
        if (usermode_description_used[i] &&
            !usermode_description_is_directory[i])
            vfs_close(&usermode_files[i]);
        usermode_description_used[i] = false;
        usermode_descriptor_used[i] = false;
        usermode_descriptor_description[i] = UINT8_MAX;
        usermode_descriptor_flags[i] = 0U;
        usermode_description_is_directory[i] = false;
        usermode_directory_offsets[i] = 0U;
        usermode_directory_paths[i][0] = '\0';
    }
}

bool usermode_execute(uint64_t root_physical, uint64_t entry_point,
                      uint64_t stack_pointer, uint64_t kernel_stack_top,
                      uint64_t *exit_status) {
    if (root_physical == 0U || entry_point == 0U ||
        stack_pointer == 0U || kernel_stack_top == 0U ||
        (kernel_stack_top & 0x0FU) != 0U || exit_status == NULL ||
        !nexus_fpu_available()) {
        return false;
    }

    const uint64_t previous_kernel_stack = gdt_get_kernel_stack();
    if (previous_kernel_stack == 0U ||
        !gdt_set_kernel_stack(kernel_stack_top)) {
        return false;
    }

    const bool linux_syscall_active = nexus_linux_syscall_available();
    const uint64_t previous_linux_stack =
        linux_syscall_active ? nexus_linux_syscall_get_kernel_stack() : 0U;
    if (linux_syscall_active &&
        !nexus_linux_syscall_set_kernel_stack(kernel_stack_top)) {
        (void)gdt_set_kernel_stack(previous_kernel_stack);
        return false;
    }

    if (!nexus_fpu_user_begin()) {
        (void)gdt_set_kernel_stack(previous_kernel_stack);
        if (linux_syscall_active)
            (void)nexus_linux_syscall_set_kernel_stack(previous_linux_stack);
        return false;
    }

    if (linux_syscall_active) nexus_linux_user_context_begin();
    usermode_close_all_files();
    usermode_output_reset();
    usermode_exit_status = UINT64_MAX;
    usermode_exit_seen = false;
    usermode_write_rejected = false;

    nexus_enter_user(root_physical, entry_point, stack_pointer,
                     kernel_stack_top);

    const bool exited = usermode_exit_seen;
    const uint64_t status = usermode_exit_status;
    if (linux_syscall_active) nexus_linux_user_context_end();
    const bool fpu_restored = nexus_fpu_user_end();
    usermode_close_all_files();
    const bool stack_restored = gdt_set_kernel_stack(previous_kernel_stack);
    const bool linux_stack_restored = !linux_syscall_active ||
        nexus_linux_syscall_set_kernel_stack(previous_linux_stack);
    *exit_status = status;
    return exited && stack_restored && linux_stack_restored && fpu_restored;
}

bool usermode_run_selftest(void) {
    size_t elf_file_size;
    if (!build_test_elf(&elf_file_size)) return false;

    uint32_t pid = 0U;
    if (!process_spawn_elf("BOOTTEST", usermode_test_elf, elf_file_size, &pid))
        return false;

    uint64_t exit_status = UINT64_MAX;
    const bool executed = process_run(pid, &exit_status);
    char captured_output[sizeof(test_message)] = {0};
    bool output_truncated = false;
    const size_t output_length = usermode_console_output_copy(
        captured_output, sizeof(captured_output), &output_truncated);
    bool output_matches = output_length == sizeof(test_message) - 1U &&
                          !output_truncated;
    for (size_t i = 0U; i < output_length && output_matches; ++i) {
        if (captured_output[i] != test_message[i]) output_matches = false;
    }
    const bool native_result_ok = executed &&
        exit_status == USER_EXIT_STATUS && usermode_write_rejected &&
        output_matches;
    if (!process_reap(pid) || !native_result_ok) return false;

    /* Older processors may still boot Nexus without enabling Linux SYSCALL. */
    if (!nexus_linux_syscall_available()) return true;
    if (!build_linux_syscall_test_elf(&elf_file_size) ||
        !process_spawn_elf("LINUXABI", usermode_test_elf, elf_file_size, &pid))
        return false;

    exit_status = UINT64_MAX;
    const bool linux_executed = process_run(pid, &exit_status);
    char linux_output[sizeof(linux_syscall_test_message)] = {0};
    output_truncated = false;
    const size_t linux_output_length = usermode_console_output_copy(
        linux_output, sizeof(linux_output), &output_truncated);
    bool linux_output_matches =
        linux_output_length == sizeof(linux_syscall_test_message) - 1U &&
        !output_truncated;
    for (size_t i = 0U; i < linux_output_length && linux_output_matches; ++i) {
        if (linux_output[i] != linux_syscall_test_message[i])
            linux_output_matches = false;
    }
    const bool linux_result_ok =
        linux_executed && exit_status == USER_EXIT_STATUS &&
        linux_output_matches;
    return process_reap(pid) && linux_result_ok;
}

int64_t usermode_sys_write_count(uint64_t descriptor,
                                  uint64_t user_address, uint64_t length) {
    static char kernel_buffer[128U];
    if (descriptor != 1U && descriptor != 2U) return -NEXUS_EBADF;
    if (length == 0U) return 0;
    if (length > sizeof(kernel_buffer)) return -NEXUS_EINVAL;
    if (!paging_copy_from_user(kernel_buffer, user_address, (size_t)length))
        return -NEXUS_EFAULT;

    /* Never dereference a userspace pointer directly in ring 0. */
    usermode_output_append(kernel_buffer, (size_t)length);
    serial_write_n(kernel_buffer, (size_t)length);
    serial_write("\r\n");
    return (int64_t)length;
}

bool usermode_sys_write(uint64_t user_address, uint64_t length) {
    return usermode_sys_write_count(1U, user_address, length) >= 0;
}

/* Read-only descriptor table for the current bootstrap user process. */
int64_t usermode_sys_writev(uint64_t descriptor, uint64_t user_iov,
                            uint64_t iov_count) {
    if (descriptor != 1U && descriptor != 2U) return -NEXUS_EBADF;
    if (iov_count > NEXUS_LINUX_IOV_MAX) return -NEXUS_EINVAL;
    if (iov_count == 0U) return 0;
    struct nexus_linux_iovec vectors[NEXUS_LINUX_IOV_MAX];
    const size_t bytes = (size_t)iov_count * sizeof(vectors[0]);
    if (!paging_copy_from_user(vectors, user_iov, bytes))
        return -NEXUS_EFAULT;

    uint64_t total = 0U;
    for (uint64_t i = 0U; i < iov_count; ++i) {
        const struct nexus_linux_iovec *vector = &vectors[i];
        if (vector->length > (uint64_t)INT64_MAX - total)
            return total != 0U ? (int64_t)total : -NEXUS_EINVAL;
        if (vector->base > UINT64_MAX - vector->length)
            return total != 0U ? (int64_t)total : -NEXUS_EFAULT;
        uint64_t copied = 0U;
        while (copied < vector->length) {
            uint64_t amount = vector->length - copied;
            if (amount > 128U) amount = 128U;
            const int64_t result = usermode_sys_write_count(
                descriptor, vector->base + copied, amount);
            if (result < 0)
                return total != 0U ? (int64_t)total : result;
            if (result == 0) return (int64_t)total;
            copied += (uint64_t)result;
            total += (uint64_t)result;
            if ((uint64_t)result < amount) return (int64_t)total;
        }
    }
    return (int64_t)total;
}

int64_t usermode_sys_open_flags(uint64_t user_path, bool close_on_exec) {
    char path[NEXUS_VFS_NAME_MAX];
    if (!paging_copy_from_user(path, user_path, sizeof(path)))
        return -NEXUS_EFAULT;

    size_t length = 0U;
    while (length < sizeof(path) && path[length] != '\0') {
        if (path[length] == '/' || path[length] == '\\')
            return -NEXUS_EINVAL;
        ++length;
    }
    if (length == 0U) return -NEXUS_EINVAL;
    if (length == sizeof(path)) return -NEXUS_ENAMETOOLONG;
    if (!vfs_has_filesystem()) return -NEXUS_ENODEV;

    size_t descriptor_slot = USERMODE_FILE_SLOTS;
    size_t description_slot = USERMODE_FILE_SLOTS;
    for (size_t i = 0U; i < USERMODE_FILE_SLOTS; ++i) {
        if (descriptor_slot == USERMODE_FILE_SLOTS &&
            !usermode_descriptor_used[i])
            descriptor_slot = i;
        if (description_slot == USERMODE_FILE_SLOTS &&
            !usermode_description_used[i])
            description_slot = i;
    }
    if (descriptor_slot == USERMODE_FILE_SLOTS ||
        description_slot == USERMODE_FILE_SLOTS)
        return -NEXUS_EMFILE;
    if (!vfs_open_readonly(path, &usermode_files[description_slot]))
        return -NEXUS_ENOENT;

    usermode_description_used[description_slot] = true;
    usermode_descriptor_used[descriptor_slot] = true;
    usermode_descriptor_description[descriptor_slot] =
        (uint8_t)description_slot;
    usermode_descriptor_flags[descriptor_slot] =
        close_on_exec ? LINUX_FD_CLOEXEC : 0U;
    return (int64_t)(USERMODE_FD_BASE + descriptor_slot);
}


int64_t usermode_sys_open_directory(uint64_t user_path,
                                    bool close_on_exec) {
    char path[NEXUS_VFS_NAME_MAX];
    if (!paging_copy_from_user(path, user_path, sizeof(path)))
        return -NEXUS_EFAULT;
    if (path[0] != '.' || path[1] != '\0')
        return -NEXUS_EINVAL;
    if (!vfs_has_filesystem()) return -NEXUS_ENODEV;

    char current_path[NEXUS_VFS_NAME_MAX];
    size_t path_length = 0U;
    if (!vfs_current_path(current_path, sizeof(current_path)))
        return -NEXUS_EIO;
    while (path_length < sizeof(current_path) &&
           current_path[path_length] != '\0')
        ++path_length;
    if (path_length == sizeof(current_path)) return -NEXUS_EIO;

    size_t descriptor_slot = USERMODE_FILE_SLOTS;
    size_t description_slot = USERMODE_FILE_SLOTS;
    for (size_t i = 0U; i < USERMODE_FILE_SLOTS; ++i) {
        if (descriptor_slot == USERMODE_FILE_SLOTS &&
            !usermode_descriptor_used[i])
            descriptor_slot = i;
        if (description_slot == USERMODE_FILE_SLOTS &&
            !usermode_description_used[i])
            description_slot = i;
    }
    if (descriptor_slot == USERMODE_FILE_SLOTS ||
        description_slot == USERMODE_FILE_SLOTS)
        return -NEXUS_EMFILE;

    if (!paging_copy_from_user(path, user_path, sizeof(path)))
        return -NEXUS_EFAULT;
    usermode_description_used[description_slot] = true;
    usermode_descriptor_used[descriptor_slot] = true;
    usermode_descriptor_description[descriptor_slot] =
        (uint8_t)description_slot;
    usermode_descriptor_flags[descriptor_slot] =
        close_on_exec ? LINUX_FD_CLOEXEC : 0U;
    usermode_description_is_directory[description_slot] = true;
    usermode_directory_offsets[description_slot] = 0U;
    for (size_t i = 0U; i <= path_length; ++i)
        usermode_directory_paths[description_slot][i] = current_path[i];
    return (int64_t)(USERMODE_FD_BASE + descriptor_slot);
}

int64_t usermode_sys_open(uint64_t user_path) {
    return usermode_sys_open_flags(user_path, false);
}

int64_t usermode_sys_read(uint64_t descriptor, uint64_t user_buffer,
                          uint64_t length) {
    if (descriptor < USERMODE_FD_BASE ||
        descriptor >= USERMODE_FD_BASE + USERMODE_FILE_SLOTS) {
        return -NEXUS_EBADF;
    }
    size_t description_slot = 0U;
    if (!usermode_resolve_descriptor(descriptor, NULL, &description_slot))
        return -NEXUS_EBADF;
    if (usermode_description_is_directory[description_slot])
        return -NEXUS_EISDIR;
    if (length == 0U) return 0;
    if (length > NEXUS_VFS_READ_CHUNK) return -NEXUS_EINVAL;
    if (!paging_user_range_writable(user_buffer, (size_t)length)) {
        return -NEXUS_EFAULT;
    }

    static uint8_t read_buffer[NEXUS_VFS_READ_CHUNK];
    size_t bytes_read = 0;
    if (!vfs_read(&usermode_files[description_slot], read_buffer, (size_t)length,
                  &bytes_read)) {
        return -NEXUS_EIO;
    }
    if (!paging_copy_to_user(user_buffer, read_buffer, bytes_read)) {
        return -NEXUS_EFAULT;
    }
    return (int64_t)bytes_read;
}



int64_t usermode_sys_readv(uint64_t descriptor, uint64_t user_iov,
                           uint64_t iov_count) {
    if (iov_count > NEXUS_LINUX_IOV_MAX) return -NEXUS_EINVAL;
    if (iov_count == 0U) return 0;
    struct nexus_linux_iovec vectors[NEXUS_LINUX_IOV_MAX];
    const size_t bytes = (size_t)iov_count * sizeof(vectors[0]);
    if (!paging_copy_from_user(vectors, user_iov, bytes))
        return -NEXUS_EFAULT;

    uint64_t total = 0U;
    for (uint64_t i = 0U; i < iov_count; ++i) {
        const struct nexus_linux_iovec *vector = &vectors[i];
        if (vector->length > (uint64_t)INT64_MAX - total)
            return total != 0U ? (int64_t)total : -NEXUS_EINVAL;
        if (vector->base > UINT64_MAX - vector->length)
            return total != 0U ? (int64_t)total : -NEXUS_EFAULT;
        uint64_t copied = 0U;
        while (copied < vector->length) {
            uint64_t amount = vector->length - copied;
            if (amount > NEXUS_VFS_READ_CHUNK)
                amount = NEXUS_VFS_READ_CHUNK;
            const int64_t result = usermode_sys_read(
                descriptor, vector->base + copied, amount);
            if (result < 0)
                return total != 0U ? (int64_t)total : result;
            if (result == 0) return (int64_t)total;
            copied += (uint64_t)result;
            total += (uint64_t)result;
            if ((uint64_t)result < amount) return (int64_t)total;
        }
    }
    return (int64_t)total;
}

int64_t usermode_sys_pread64(uint64_t descriptor, uint64_t user_buffer,
                             uint64_t length, uint64_t raw_offset) {
    size_t description_slot = 0U;
    if (!usermode_resolve_descriptor(descriptor, NULL, &description_slot))
        return -NEXUS_EBADF;
    if (usermode_description_is_directory[description_slot])
        return -NEXUS_EISDIR;
    if ((int64_t)raw_offset < 0) return -NEXUS_EINVAL;
    if (length == 0U) return 0;
    if (length > NEXUS_VFS_READ_CHUNK)
        length = NEXUS_VFS_READ_CHUNK;
    if (raw_offset > UINT32_MAX) return 0;

    struct nexus_vfs_file *file = &usermode_files[description_slot];
    uint32_t file_size = 0U;
    if (!vfs_file_size(file, &file_size)) return -NEXUS_EIO;
    if (raw_offset >= file_size) return 0;
    const uint64_t available = (uint64_t)file_size - raw_offset;
    if (length > available) length = available;
    if (!paging_user_range_writable(user_buffer, (size_t)length))
        return -NEXUS_EFAULT;

    static uint8_t staging[NEXUS_VFS_READ_CHUNK];
    const uint32_t saved_offset = file->offset;
    file->offset = (uint32_t)raw_offset;
    size_t bytes_read = 0U;
    const bool read_ok = vfs_read(file, staging, (size_t)length, &bytes_read);
    file->offset = saved_offset;
    if (!read_ok) return -NEXUS_EIO;
    if (bytes_read > length) return -NEXUS_EIO;
    if (bytes_read != 0U &&
        !paging_copy_to_user(user_buffer, staging, bytes_read))
        return -NEXUS_EFAULT;
    return (int64_t)bytes_read;
}


int64_t usermode_sys_mmap_file(uint64_t descriptor, uint64_t file_offset,
                               uint64_t user_address, uint64_t length) {
    static uint8_t staging[NEXUS_VFS_READ_CHUNK];
    if (descriptor < USERMODE_FD_BASE ||
        descriptor >= USERMODE_FD_BASE + USERMODE_FILE_SLOTS)
        return -NEXUS_EBADF;
    size_t description_slot = 0U;
    if (!usermode_resolve_descriptor(descriptor, NULL, &description_slot))
        return -NEXUS_EBADF;
    if (usermode_description_is_directory[description_slot])
        return -NEXUS_EISDIR;
    if (length == 0U || (file_offset & 0xFFFULL) != 0U)
        return -NEXUS_EINVAL;
    if (file_offset > UINT32_MAX) return -NEXUS_EFBIG;

    uint32_t file_size = 0U;
    if (!vfs_file_size(&usermode_files[description_slot], &file_size))
        return -NEXUS_EIO;
    if (file_offset >= file_size ||
        length > (uint64_t)file_size - file_offset)
        return -NEXUS_EFBIG;
    if (user_address > UINT64_MAX - length)
        return -NEXUS_EFAULT;

    const uint32_t saved_offset = usermode_files[description_slot].offset;
    usermode_files[description_slot].offset = (uint32_t)file_offset;
    uint64_t copied = 0U;
    int64_t result = 0;
    while (copied < length) {
        const uint64_t remaining = length - copied;
        const size_t requested = remaining > sizeof(staging)
            ? sizeof(staging) : (size_t)remaining;
        size_t bytes_read = 0U;
        if (!vfs_read(&usermode_files[description_slot], staging, requested,
                      &bytes_read) || bytes_read == 0U ||
            bytes_read > requested) {
            result = -NEXUS_EIO;
            break;
        }
        if (!paging_copy_to_user(user_address + copied, staging,
                                 bytes_read)) {
            result = -NEXUS_EFAULT;
            break;
        }
        copied += bytes_read;
    }
    /* mmap must not change the caller's descriptor file offset. */
    usermode_files[description_slot].offset = saved_offset;
    if (result < 0) return result;
    return copied == length ? (int64_t)copied : -NEXUS_EIO;
}

int64_t usermode_sys_file_write(uint64_t user_path,
                                uint64_t user_buffer, uint64_t length) {
    char path[NEXUS_VFS_NAME_MAX];
    static uint8_t write_buffer[NEXUS_VFS_RAM_MAX_FILE_SIZE];

    if (!paging_copy_from_user(path, user_path, sizeof(path)))
        return -NEXUS_EFAULT;
    size_t path_length = 0U;
    while (path_length < sizeof(path) && path[path_length] != '\0') {
        if (path[path_length] == '/' || path[path_length] == '\\')
            return -NEXUS_EINVAL;
        ++path_length;
    }
    if (path_length == 0U) return -NEXUS_EINVAL;
    if (path_length == sizeof(path)) return -NEXUS_ENAMETOOLONG;
    if (length > sizeof(write_buffer)) return -NEXUS_EFBIG;
    if (length != 0U &&
        !paging_copy_from_user(write_buffer, user_buffer, (size_t)length))
        return -NEXUS_EFAULT;
    if (!vfs_write_file(path, write_buffer, (size_t)length))
        return -NEXUS_EIO;
    return (int64_t)length;
}

int64_t usermode_sys_close(uint64_t descriptor) {
    size_t descriptor_slot = 0U;
    size_t description_slot = 0U;
    if (!usermode_resolve_descriptor(
            descriptor, &descriptor_slot, &description_slot))
        return -NEXUS_EBADF;

    usermode_descriptor_used[descriptor_slot] = false;
    usermode_descriptor_description[descriptor_slot] = UINT8_MAX;
    usermode_descriptor_flags[descriptor_slot] = 0U;

    bool still_referenced = false;
    for (size_t i = 0U; i < USERMODE_FILE_SLOTS; ++i) {
        if (usermode_descriptor_used[i] &&
            usermode_descriptor_description[i] == description_slot) {
            still_referenced = true;
            break;
        }
    }
    if (!still_referenced) {
        if (!usermode_description_is_directory[description_slot])
            vfs_close(&usermode_files[description_slot]);
        usermode_description_used[description_slot] = false;
        usermode_description_is_directory[description_slot] = false;
        usermode_directory_offsets[description_slot] = 0U;
        usermode_directory_paths[description_slot][0] = '\0';
    }
    return 0;
}

int64_t usermode_sys_fcntl(uint64_t descriptor, uint64_t command,
                           uint64_t argument) {
    size_t descriptor_slot = 0U;
    size_t description_slot = 0U;
    if (!usermode_resolve_descriptor(
            descriptor, &descriptor_slot, &description_slot))
        return -NEXUS_EBADF;
    (void)description_slot;

    switch ((uint32_t)command) {
        case LINUX_F_GETFD:
            return (int64_t)usermode_descriptor_flags[descriptor_slot];

        case LINUX_F_SETFD:
            if ((argument & ~(uint64_t)LINUX_FD_CLOEXEC) != 0U)
                return -NEXUS_EINVAL;
            usermode_descriptor_flags[descriptor_slot] = (uint32_t)argument;
            return 0;

        case LINUX_F_GETFL:
            /* Directory descriptors also report O_DIRECTORY. */
            return usermode_description_is_directory[description_slot]
                ? (int64_t)LINUX_O_DIRECTORY : 0;

        case LINUX_F_SETFL:
            /* No mutable status flags are implemented by this VFS backend. */
            return argument == 0U ? 0 : -NEXUS_EINVAL;

        case LINUX_F_DUPFD:
        case LINUX_F_DUPFD_CLOEXEC: {
            if (argument > USERMODE_FILE_SLOTS + USERMODE_FD_BASE - 1U)
                return -NEXUS_EMFILE;
            size_t new_slot = argument <= USERMODE_FD_BASE
                ? 0U : (size_t)(argument - USERMODE_FD_BASE);
            while (new_slot < USERMODE_FILE_SLOTS &&
                   usermode_descriptor_used[new_slot])
                ++new_slot;
            if (new_slot >= USERMODE_FILE_SLOTS) return -NEXUS_EMFILE;
            usermode_descriptor_used[new_slot] = true;
            usermode_descriptor_description[new_slot] =
                usermode_descriptor_description[descriptor_slot];
            usermode_descriptor_flags[new_slot] =
                command == LINUX_F_DUPFD_CLOEXEC
                    ? LINUX_FD_CLOEXEC : 0U;
            return (int64_t)(USERMODE_FD_BASE + new_slot);
        }

        default:
            return -NEXUS_ENOSYS;
    }
}

int64_t usermode_sys_dup(uint64_t old_descriptor) {
    size_t description_slot = 0U;
    if (!usermode_resolve_descriptor(
            old_descriptor, NULL, &description_slot))
        return -NEXUS_EBADF;
    for (size_t slot = 0U; slot < USERMODE_FILE_SLOTS; ++slot) {
        if (usermode_descriptor_used[slot]) continue;
        usermode_descriptor_used[slot] = true;
        usermode_descriptor_description[slot] = (uint8_t)description_slot;
        usermode_descriptor_flags[slot] = 0U;
        return (int64_t)(USERMODE_FD_BASE + slot);
    }
    return -NEXUS_EMFILE;
}

int64_t usermode_sys_dup2(uint64_t old_descriptor,
                          uint64_t new_descriptor,
                          bool close_on_exec, bool same_is_success) {
    size_t old_description = 0U;
    if (!usermode_resolve_descriptor(
            old_descriptor, NULL, &old_description))
        return -NEXUS_EBADF;
    if (old_descriptor == new_descriptor)
        return same_is_success ? (int64_t)new_descriptor : -NEXUS_EINVAL;
    if (new_descriptor < USERMODE_FD_BASE) return -NEXUS_EBADF;
    if (new_descriptor >= USERMODE_FD_BASE + USERMODE_FILE_SLOTS)
        return -NEXUS_EMFILE;

    if (usermode_descriptor_used[new_descriptor - USERMODE_FD_BASE]) {
        if (usermode_sys_close(new_descriptor) < 0) return -NEXUS_EBADF;
    }
    const size_t new_slot = (size_t)(new_descriptor - USERMODE_FD_BASE);
    usermode_descriptor_used[new_slot] = true;
    usermode_descriptor_description[new_slot] = (uint8_t)old_description;
    usermode_descriptor_flags[new_slot] =
        close_on_exec ? LINUX_FD_CLOEXEC : 0U;
    return (int64_t)new_descriptor;
}

struct linux_statx_timestamp {
    int64_t seconds;
    uint32_t nanoseconds;
    int32_t reserved;
};


struct linux_x86_64_dirent64_header {
    uint64_t inode;
    int64_t offset;
    uint16_t record_length;
    uint8_t type;
} __attribute__((packed));
_Static_assert(sizeof(struct linux_x86_64_dirent64_header) == 19U,
               "Linux dirent64 header must be 19 bytes");

static uint64_t usermode_linux_name_inode(const char *name) {
    uint64_t value = 1469598103934665603ULL;
    for (size_t i = 0U; name[i] != '\0'; ++i) {
        value ^= (uint8_t)name[i];
        value *= 1099511628211ULL;
    }
    return value == 0U ? 1U : value;
}

int64_t usermode_sys_getdents64(uint64_t descriptor,
                               uint64_t user_buffer, uint64_t count) {
    size_t description_slot = 0U;
    if (!usermode_resolve_descriptor(descriptor, NULL, &description_slot))
        return -NEXUS_EBADF;
    if (!usermode_description_is_directory[description_slot])
        return -NEXUS_ENOTDIR;
    if (count == 0U) return 0;
    if (count > NEXUS_VFS_READ_CHUNK) count = NEXUS_VFS_READ_CHUNK;
    if (user_buffer > UINT64_MAX - count) return -NEXUS_EFAULT;

    char current_path[NEXUS_VFS_NAME_MAX];
    if (!vfs_current_path(current_path, sizeof(current_path)))
        return -NEXUS_EIO;
    for (size_t i = 0U; i < NEXUS_VFS_NAME_MAX; ++i) {
        if (current_path[i] !=
            usermode_directory_paths[description_slot][i])
            return -NEXUS_EIO;
        if (current_path[i] == '\0') break;
    }

    const uint64_t offset = usermode_directory_offsets[description_slot];
    const uint64_t total_entries = 2U + vfs_root_entry_count();
    if (offset >= total_entries) return 0;

    uint64_t written = 0U;
    uint64_t cursor = offset;
    while (cursor < total_entries) {
        struct nexus_vfs_dirent entry = {0};
        const char *name = NULL;
        uint8_t type = 0U;
        uint64_t inode = 1U;
        if (cursor == 0U) {
            name = ".";
            type = 4U; /* DT_DIR */
            inode = 1U;
        } else if (cursor == 1U) {
            name = "..";
            type = 4U;
            inode = 1U;
        } else {
            if (!vfs_root_entry((size_t)(cursor - 2U), &entry))
                return written != 0U ? (int64_t)written : -NEXUS_EIO;
            name = entry.name;
            type = entry.type == NEXUS_VFS_DIRECTORY ? 4U : 8U;
            inode = usermode_linux_name_inode(name);
        }

        size_t name_length = 0U;
        while (name_length < NEXUS_VFS_NAME_MAX && name[name_length] != '\0')
            ++name_length;
        if (name_length == NEXUS_VFS_NAME_MAX)
            return written != 0U ? (int64_t)written : -NEXUS_EIO;
        const size_t record_length =
            (sizeof(struct linux_x86_64_dirent64_header) +
             name_length + 1U + 7U) & ~(size_t)7U;
        if (record_length > count - written)
            return written != 0U ? (int64_t)written : -NEXUS_EINVAL;

        uint8_t record[64U] = {0};
        if (record_length > sizeof(record))
            return written != 0U ? (int64_t)written : -NEXUS_EIO;
        struct linux_x86_64_dirent64_header header = {
            .inode = inode,
            .offset = (int64_t)(cursor + 1U),
            .record_length = (uint16_t)record_length,
            .type = type
        };
        for (size_t i = 0U; i < sizeof(header); ++i)
            record[i] = ((const uint8_t *)&header)[i];
        for (size_t i = 0U; i < name_length; ++i)
            record[sizeof(header) + i] = (uint8_t)name[i];

        if (!paging_copy_to_user(user_buffer + written,
                                 record, record_length))
            return written != 0U ? (int64_t)written : -NEXUS_EFAULT;
        written += record_length;
        ++cursor;
        usermode_directory_offsets[description_slot] = cursor;
    }
    return (int64_t)written;
}


struct linux_x86_64_statx {
    uint32_t mask;
    uint32_t block_size;
    uint64_t attributes;
    uint32_t link_count;
    uint32_t user_id;
    uint32_t group_id;
    uint16_t mode;
    uint16_t reserved0;
    uint64_t inode;
    uint64_t size;
    uint64_t blocks;
    uint64_t attributes_mask;
    struct linux_statx_timestamp access_time;
    struct linux_statx_timestamp birth_time;
    struct linux_statx_timestamp change_time;
    struct linux_statx_timestamp modify_time;
    uint32_t rdev_major;
    uint32_t rdev_minor;
    uint32_t dev_major;
    uint32_t dev_minor;
    uint64_t mount_id;
    uint32_t direct_io_memory_alignment;
    uint32_t direct_io_offset_alignment;
    uint64_t subvolume;
    uint32_t atomic_write_unit_min;
    uint32_t atomic_write_unit_max;
    uint32_t atomic_write_segments_max;
    uint32_t direct_io_read_offset_alignment;
    uint32_t atomic_write_unit_max_opt;
    uint32_t reserved1;
    uint64_t reserved2[8];
};
_Static_assert(sizeof(struct linux_x86_64_statx) == 256U,
               "Linux x86-64 statx ABI must be 256 bytes");
_Static_assert(offsetof(struct linux_x86_64_statx, inode) == 0x20U,
               "Linux statx inode offset mismatch");
_Static_assert(offsetof(struct linux_x86_64_statx, access_time) == 0x40U,
               "Linux statx timestamp offset mismatch");
_Static_assert(offsetof(struct linux_x86_64_statx, mount_id) == 0x90U,
               "Linux statx mount ID offset mismatch");

#define LINUX_STATX_TYPE   0x0001U
#define LINUX_STATX_MODE   0x0002U
#define LINUX_STATX_NLINK  0x0004U
#define LINUX_STATX_UID    0x0008U
#define LINUX_STATX_GID    0x0010U
#define LINUX_STATX_INO    0x0100U
#define LINUX_STATX_SIZE   0x0200U
#define LINUX_STATX_BLOCKS 0x0400U
#define LINUX_STATX_RETURNED_MASK 0x071FU
#define LINUX_STATX_KNOWN_REQUEST_MASK 0x00007FFFU

struct linux_x86_64_stat {
    uint64_t device;
    uint64_t inode;
    uint64_t link_count;
    uint32_t mode;
    uint32_t user_id;
    uint32_t group_id;
    uint32_t pad0;
    uint64_t special_device;
    int64_t size;
    int64_t block_size;
    int64_t blocks;
    int64_t access_seconds;
    uint64_t access_nanoseconds;
    int64_t modify_seconds;
    uint64_t modify_nanoseconds;
    int64_t change_seconds;
    uint64_t change_nanoseconds;
    int64_t reserved[3];
};
_Static_assert(sizeof(struct linux_x86_64_stat) == 144U,
               "Linux x86-64 struct stat ABI must be 144 bytes");

static bool usermode_linux_copy_leaf_path(uint64_t user_path,
                                          char path[NEXUS_VFS_NAME_MAX]) {
    if (!paging_copy_from_user(path, user_path, NEXUS_VFS_NAME_MAX))
        return false;
    size_t length = 0U;
    while (length < NEXUS_VFS_NAME_MAX && path[length] != '\0') {
        if (path[length] == '/' || path[length] == '\\') return false;
        ++length;
    }
    if (length == 0U || length >= NEXUS_VFS_NAME_MAX) return false;
    if (length == 1U && path[0] == '.') return false;
    if (length == 2U && path[0] == '.' && path[1] == '.') return false;
    return true;
}

static bool usermode_linux_fill_stat(const struct nexus_vfs_file *file,
                                     uint64_t inode,
                                     struct linux_x86_64_stat *value) {
    if (file == NULL || value == NULL) return false;
    uint32_t size = 0U;
    if (!vfs_file_size(file, &size)) return false;
    *value = (struct linux_x86_64_stat){
        .device = 1U,
        .inode = inode == 0U ? 1U : inode,
        .link_count = 1U,
        .mode = 0100444U, /* S_IFREG | 0444 */
        .user_id = 0U,
        .group_id = 0U,
        .special_device = 0U,
        .size = (int64_t)size,
        .block_size = 4096,
        .blocks = ((int64_t)size + 511LL) / 512LL
    };
    return true;
}

int64_t usermode_sys_fstat(uint64_t descriptor, uint64_t user_stat) {
    if (descriptor < USERMODE_FD_BASE ||
        descriptor >= USERMODE_FD_BASE + USERMODE_FILE_SLOTS)
        return -NEXUS_EBADF;
    size_t description_slot = 0U;
    if (!usermode_resolve_descriptor(descriptor, NULL, &description_slot))
        return -NEXUS_EBADF;

    struct linux_x86_64_stat value;
    if (usermode_description_is_directory[description_slot]) {
        value = (struct linux_x86_64_stat){
            .device = 1U,
            .inode = 1U,
            .link_count = 2U,
            .mode = 0040555U, /* S_IFDIR | 0555 */
            .user_id = 0U,
            .group_id = 0U,
            .size = 0,
            .block_size = 4096,
            .blocks = 0
        };
    } else if (!usermode_linux_fill_stat(
            &usermode_files[description_slot],
            (uint64_t)description_slot + 1U, &value)) {
        return -NEXUS_EIO;
    }
    return paging_copy_to_user(user_stat, &value, sizeof(value))
        ? 0 : -NEXUS_EFAULT;
}

int64_t usermode_sys_getcwd(uint64_t user_buffer, uint64_t buffer_size) {
    char path[NEXUS_VFS_NAME_MAX];
    if (buffer_size == 0U)
        return -NEXUS_EINVAL;
    if (!vfs_current_path(path, sizeof(path))) return -NEXUS_EIO;
    size_t length = 0U;
    while (length < sizeof(path) && path[length] != '\0') ++length;
    if (length == sizeof(path)) return -NEXUS_EIO;
    if (buffer_size <= length) return -NEXUS_ERANGE;
    return paging_copy_to_user(user_buffer, path, length + 1U)
        ? (int64_t)user_buffer : -NEXUS_EFAULT;
}

int64_t usermode_sys_access(uint64_t user_path, uint64_t mode) {
    if ((mode & ~7ULL) != 0U) return -NEXUS_EINVAL;
    /* VFS handles are read-only: existence and read checks are supportable. */
    if ((mode & (2ULL | 1ULL)) != 0U) return -NEXUS_EACCES;
    char path[NEXUS_VFS_NAME_MAX];
    if (!usermode_linux_copy_leaf_path(user_path, path))
        return -NEXUS_EFAULT;
    struct nexus_vfs_file file;
    if (!vfs_open_readonly(path, &file)) return -NEXUS_ENOENT;
    vfs_close(&file);
    return 0;
}

int64_t usermode_sys_newfstatat(uint64_t directory_fd,
                                uint64_t user_path,
                                uint64_t user_stat,
                                uint64_t flags) {
    if ((int64_t)directory_fd != -100LL || flags != 0U)
        return -NEXUS_EINVAL;
    char path[NEXUS_VFS_NAME_MAX];
    if (!usermode_linux_copy_leaf_path(user_path, path))
        return -NEXUS_EFAULT;
    struct nexus_vfs_file file;
    if (!vfs_open_readonly(path, &file)) return -NEXUS_ENOENT;

    /* A deterministic name hash gives stat(path) a stable synthetic inode. */
    uint64_t inode = 1469598103934665603ULL;
    for (size_t i = 0U; path[i] != '\0'; ++i) {
        inode ^= (uint8_t)path[i];
        inode *= 1099511628211ULL;
    }
    struct linux_x86_64_stat value;
    const bool valid = usermode_linux_fill_stat(&file, inode, &value);
    vfs_close(&file);
    if (!valid) return -NEXUS_EIO;
    return paging_copy_to_user(user_stat, &value, sizeof(value))
        ? 0 : -NEXUS_EFAULT;
}


int64_t usermode_sys_statx(uint64_t directory_fd, uint64_t user_path,
                           uint64_t flags, uint64_t mask,
                           uint64_t user_statx) {
    if ((int64_t)directory_fd != -100LL || flags != 0U ||
        (mask & ~LINUX_STATX_KNOWN_REQUEST_MASK) != 0U)
        return -NEXUS_EINVAL;

    char path[NEXUS_VFS_NAME_MAX];
    if (!usermode_linux_copy_leaf_path(user_path, path))
        return -NEXUS_EFAULT;

    struct nexus_vfs_file file;
    if (!vfs_open_readonly(path, &file)) return -NEXUS_ENOENT;

    uint32_t file_size = 0U;
    if (!vfs_file_size(&file, &file_size)) {
        vfs_close(&file);
        return -NEXUS_EIO;
    }

    /* Stable per-name hash; metadata not supplied by VFS remains unavailable. */
    uint64_t inode = 1469598103934665603ULL;
    for (size_t i = 0U; path[i] != '\0'; ++i) {
        inode ^= (uint8_t)path[i];
        inode *= 1099511628211ULL;
    }
    if (inode == 0U) inode = 1U;

    const struct linux_x86_64_statx value = {
        .mask = LINUX_STATX_RETURNED_MASK,
        .block_size = 4096U,
        .attributes = 0U,
        .link_count = 1U,
        .user_id = 0U,
        .group_id = 0U,
        .mode = 0100444U, /* S_IFREG | 0444 */
        .inode = inode,
        .size = file_size,
        .blocks = ((uint64_t)file_size + 511U) / 512U,
        .attributes_mask = 0U
        /* All four timestamps, device IDs and mount IDs are unavailable. */
    };
    vfs_close(&file);

    return paging_copy_to_user(user_statx, &value, sizeof(value))
        ? 0 : -NEXUS_EFAULT;
}

int64_t usermode_sys_lseek(uint64_t descriptor, uint64_t raw_offset,
                           uint64_t whence) {
    if (descriptor < USERMODE_FD_BASE ||
        descriptor >= USERMODE_FD_BASE + USERMODE_FILE_SLOTS)
        return -NEXUS_EBADF;
    size_t description_slot = 0U;
    if (!usermode_resolve_descriptor(descriptor, NULL, &description_slot))
        return -NEXUS_EBADF;

    if (usermode_description_is_directory[description_slot]) {
        const int64_t offset = (int64_t)raw_offset;
        if (whence == 1U && offset == 0)
            return (int64_t)usermode_directory_offsets[description_slot];
        if (whence != 0U || offset < 0 || raw_offset > UINT32_MAX)
            return -NEXUS_EINVAL;
        usermode_directory_offsets[description_slot] = raw_offset;
        return (int64_t)raw_offset;
    }

    uint32_t file_size = 0U;
    if (!vfs_file_size(&usermode_files[description_slot], &file_size))
        return -NEXUS_EIO;

    uint64_t base = 0U;
    if (whence == 1U) {
        base = usermode_files[description_slot].offset;
    } else if (whence == 2U) {
        base = file_size;
    } else if (whence != 0U) {
        return -NEXUS_EINVAL;
    }

    const int64_t offset = (int64_t)raw_offset;
    uint64_t target = base;
    if (offset < 0) {
        const uint64_t magnitude = (uint64_t)(-(offset + 1LL)) + 1U;
        if (magnitude > base) return -NEXUS_EINVAL;
        target = base - magnitude;
    } else {
        if ((uint64_t)offset > UINT64_MAX - base)
            return -NEXUS_EINVAL;
        target = base + (uint64_t)offset;
    }

    /* This VFS is read-only through the Linux descriptor interface. */
    if (target > file_size || target > UINT32_MAX)
        return -NEXUS_EINVAL;
    usermode_files[description_slot].offset = (uint32_t)target;
    return (int64_t)target;
}

struct linux_user_timespec {
    int64_t seconds;
    int64_t nanoseconds;
};
_Static_assert(sizeof(struct linux_user_timespec) == 16U,
               "Linux timespec ABI must be 16 bytes");

int64_t usermode_sys_nanosleep(uint64_t user_request,
                               uint64_t user_remainder) {
    (void)user_remainder; /* No signals exist yet, so sleeps complete in full. */
    struct linux_user_timespec request;
    if (!paging_copy_from_user(&request, user_request, sizeof(request)))
        return -NEXUS_EFAULT;
    if (request.seconds < 0 || request.nanoseconds < 0 ||
        request.nanoseconds >= 1000000000LL)
        return -NEXUS_EINVAL;
    if (request.seconds == 0 && request.nanoseconds == 0) return 0;

    const uint64_t seconds = (uint64_t)request.seconds;
    if (seconds > UINT64_MAX / 100U) return -NEXUS_EINVAL;
    uint64_t ticks = seconds * 100U;
    const uint64_t fraction_ticks =
        ((uint64_t)request.nanoseconds + 9999999ULL) / 10000000ULL;
    if (fraction_ticks > UINT64_MAX - ticks) return -NEXUS_EINVAL;
    ticks += fraction_ticks;
    if (ticks == 0U) ticks = 1U;
    return scheduler_sleep_ticks(ticks) ? 0 : -NEXUS_EINVAL;
}


int64_t usermode_sys_input_poll(uint64_t user_event) {
    if (!paging_user_range_writable(user_event,
                                    sizeof(struct nexus_app_input_event))) {
        return -NEXUS_EFAULT;
    }

    /* xHCI HID reports are drained by polling rather than an IRQ handler. */
    xhci_poll();
    struct nexus_input_event event;
    if (!input_pop_event(&event)) return 0;

    const struct nexus_app_input_event result = {
        .type = event.type,
        .reserved0 = 0U,
        .scancode = event.scancode,
        .mouse_buttons = event.mouse_buttons,
        .reserved1 = 0U,
        .mouse_dx = event.mouse_dx,
        .mouse_dy = event.mouse_dy,
        .mouse_wheel = event.mouse_wheel,
        .reserved2 = 0U
    };
    return paging_copy_to_user(user_event, &result, sizeof(result))
        ? 1 : -NEXUS_EFAULT;
}

int64_t usermode_sys_audio_write(uint64_t user_samples,
                                 uint64_t sample_frames) {
    if (sample_frames == 0U ||
        sample_frames > NEXUS_AC97_MAX_FRAMES)
        return -NEXUS_EINVAL;
    const size_t bytes = (size_t)sample_frames * 4U;
    if (!paging_copy_from_user(audio_staging, user_samples, bytes))
        return -NEXUS_EFAULT;
    const enum nexus_ac97_submit_result result =
        ac97_write_pcm_s16_stereo_48k(
            (const int16_t *)audio_staging, (uint32_t)sample_frames);
    switch (result) {
        case NEXUS_AC97_SUBMIT_OK: return 0;
        case NEXUS_AC97_SUBMIT_BUSY: return -NEXUS_EAGAIN;
        case NEXUS_AC97_SUBMIT_NOT_READY: return -NEXUS_ENODEV;
        case NEXUS_AC97_SUBMIT_INVALID: return -NEXUS_EINVAL;
        default: return -NEXUS_EIO;
    }
}

int64_t usermode_sys_gamepad_poll(uint64_t user_event) {
    if (!paging_user_range_writable(
            user_event, sizeof(struct nexus_app_gamepad_event)))
        return -NEXUS_EFAULT;
    xhci_poll();
    struct nexus_usb_gamepad_event event;
    if (!input_pop_gamepad_event(&event)) return 0;
    _Static_assert(sizeof(struct nexus_usb_gamepad_event) ==
                   sizeof(struct nexus_app_gamepad_event),
                   "kernel and SDK gamepad event layouts must match");
    return paging_copy_to_user(user_event, &event, sizeof(event))
        ? 1 : -NEXUS_EFAULT;
}

int64_t usermode_sys_display_info(uint64_t user_info) {
    const uint64_t width = graphics_width();
    const uint64_t height = graphics_height();
    const uint64_t pitch = graphics_pitch();
    if (width == 0U || height == 0U || pitch == 0U)
        return -NEXUS_ENODEV;
    const struct nexus_app_display_info info = {
        .structure_size = sizeof(struct nexus_app_display_info),
        .abi_version = NEXUS_APP_ABI_VERSION,
        .width = width,
        .height = height,
        .stride_bytes = pitch,
        .pixel_format = NEXUS_APP_PIXEL_XRGB8888,
        .reserved = 0U
    };
    if (!paging_user_range_writable(user_info, sizeof(info)))
        return -NEXUS_EFAULT;
    return paging_copy_to_user(user_info, &info, sizeof(info))
        ? 0 : -NEXUS_EFAULT;
}

int64_t usermode_sys_cpu_info(uint64_t user_info) {
    const struct nexus_cpu_info *cpu = nexus_cpu_get_info();
    if (cpu == NULL || !cpu->cpuid_available) return -NEXUS_ENODEV;

    uint64_t features = 0U;
    if (nexus_cpu_has_feature(NEXUS_CPU_FEATURE_SSE2))
        features |= NEXUS_APP_CPU_SSE2;
    if (nexus_cpu_has_feature(NEXUS_CPU_FEATURE_SSE42))
        features |= NEXUS_APP_CPU_SSE42;
    if (nexus_cpu_has_feature(NEXUS_CPU_FEATURE_AES))
        features |= NEXUS_APP_CPU_AES;
    if (nexus_cpu_has_feature(NEXUS_CPU_FEATURE_AVX) &&
        nexus_fpu_avx_available())
        features |= NEXUS_APP_CPU_AVX;
    if (nexus_cpu_has_feature(NEXUS_CPU_FEATURE_AVX2) &&
        nexus_fpu_avx_available())
        features |= NEXUS_APP_CPU_AVX2;
    if (nexus_cpu_has_feature(NEXUS_CPU_FEATURE_FMA) &&
        nexus_fpu_avx_available())
        features |= NEXUS_APP_CPU_FMA;
    if (nexus_cpu_has_feature(NEXUS_CPU_FEATURE_BMI1))
        features |= NEXUS_APP_CPU_BMI1;
    if (nexus_cpu_has_feature(NEXUS_CPU_FEATURE_BMI2))
        features |= NEXUS_APP_CPU_BMI2;
    if (nexus_cpu_has_feature(NEXUS_CPU_FEATURE_SHA))
        features |= NEXUS_APP_CPU_SHA;
    if (nexus_smp_online_cpu_count() > 1U)
        features |= NEXUS_APP_CPU_SMP;

    struct nexus_app_cpu_info info = {
        .structure_size = sizeof(struct nexus_app_cpu_info),
        .abi_version = NEXUS_APP_ABI_VERSION,
        .feature_flags = features,
        .physical_cores = cpu->physical_cores_per_package,
        .logical_processors = cpu->logical_processors_per_package,
        .online_processors = nexus_smp_online_cpu_count()
    };
    for (size_t i = 0U; i < sizeof(info.vendor); ++i)
        info.vendor[i] = cpu->vendor[i];
    for (size_t i = 0U; i < sizeof(info.brand); ++i)
        info.brand[i] = cpu->brand[i];

    if (!paging_user_range_writable(user_info, sizeof(info)))
        return -NEXUS_EFAULT;
    return paging_copy_to_user(user_info, &info, sizeof(info))
        ? 0 : -NEXUS_EFAULT;
}

int64_t usermode_sys_clock_ticks(void) {
    return (int64_t)timer_ticks();
}

int64_t usermode_sys_framebuffer_blit(uint64_t user_request) {
    struct nexus_app_blit_request request;
    static uint32_t staging[NEXUS_APP_FRAME_MAX_PIXELS];

    if (!paging_copy_from_user(&request, user_request, sizeof(request)))
        return -NEXUS_EFAULT;
    if (request.reserved != 0U || request.width == 0U ||
        request.height == 0U || request.stride_pixels < request.width ||
        request.width > NEXUS_APP_FRAME_MAX_PIXELS ||
        request.height > NEXUS_APP_FRAME_MAX_PIXELS / request.width ||
        request.stride_pixels > NEXUS_APP_FRAME_MAX_PIXELS) {
        return -NEXUS_EINVAL;
    }

    const uint64_t display_width = graphics_width();
    const uint64_t display_height = graphics_height();
    if (display_width == 0U || display_height == 0U ||
        request.x >= display_width || request.y >= display_height) {
        return -NEXUS_ENODEV;
    }

    uint64_t copy_width = request.width;
    uint64_t copy_height = request.height;
    if (copy_width > display_width - request.x)
        copy_width = display_width - request.x;
    if (copy_height > display_height - request.y)
        copy_height = display_height - request.y;
    if (copy_width == 0U || copy_height == 0U ||
        copy_width > NEXUS_APP_FRAME_MAX_PIXELS / copy_height) {
        return -NEXUS_EINVAL;
    }

    const uint64_t source_stride = request.stride_pixels;
    for (uint64_t row = 0U; row < copy_height; ++row) {
        if (row != 0U && source_stride >
            (UINT64_MAX / sizeof(uint32_t)) / row) {
            return -NEXUS_EFAULT;
        }
        const uint64_t source_offset =
            row * source_stride * sizeof(uint32_t);
        if (request.pixels > UINT64_MAX - source_offset)
            return -NEXUS_EFAULT;
        if (!paging_copy_from_user(staging + row * copy_width,
                request.pixels + source_offset,
                (size_t)copy_width * sizeof(uint32_t))) {
            return -NEXUS_EFAULT;
        }
    }

    if (!graphics_blit_xrgb8888(request.x, request.y, copy_width,
            copy_height, staging, (size_t)copy_width)) {
        return -NEXUS_EINVAL;
    }
    if (virtio_gpu_active() &&
        !virtio_gpu_present_region(request.x, request.y,
                                   copy_width, copy_height)) {
        return -NEXUS_EIO;
    }
    return 0;
}

int64_t usermode_sys_frame_present(void) {
    if (graphics_width() == 0U || graphics_height() == 0U)
        return -NEXUS_ENODEV;

    /* Flush the complete current surface only for the active VirtIO path. */
    if (virtio_gpu_active() && !virtio_gpu_present())
        return -NEXUS_EIO;

    (void)nexus_gaming_runtime_record_present(
        process_current_pid(), timer_monotonic_ns());
    return 0;
}

int64_t usermode_sys_game_perf_query(uint64_t user_telemetry) {
    struct nexus_app_game_telemetry request;
    if (!paging_user_range_writable(
            user_telemetry, sizeof(struct nexus_app_game_telemetry)))
        return -NEXUS_EFAULT;
    uint32_t requested_size = 0U;
    if (!paging_copy_from_user(&requested_size, user_telemetry,
                               sizeof(requested_size)))
        return -NEXUS_EFAULT;
    if (requested_size < sizeof(struct nexus_app_game_telemetry))
        return -NEXUS_EINVAL;

    const uint32_t pid = process_current_pid();
    if (pid == 0U) return -NEXUS_ENODEV;

    struct nexus_gaming_perf_report report;
    uint64_t present_events = 0U;
    uint64_t cpu_busy_ns = 0U;
    if (!nexus_gaming_runtime_get_live_report(
            pid, timer_monotonic_ns(), &report,
            &present_events, &cpu_busy_ns))
        return -NEXUS_ENODEV;

    request = (struct nexus_app_game_telemetry){
        .structure_size = sizeof(struct nexus_app_game_telemetry),
        .abi_version = NEXUS_APP_ABI_VERSION,
        .flags = 0U,
        .pid = pid,
        .elapsed_ns = report.elapsed_ns,
        .present_events = present_events,
        .frame_count = report.frame_count,
        .dropped_frames = report.dropped_frames,
        .average_fps_milli = report.average_fps_milli,
        .average_frame_time_ns = report.average_frame_time_ns,
        .minimum_frame_time_ns = report.minimum_frame_time_ns,
        .maximum_frame_time_ns = report.maximum_frame_time_ns,
        .cpu_busy_ns = cpu_busy_ns,
        .cpu_utilization_basis_points =
            report.cpu_utilization_basis_points,
        .loading_time_ns = report.loading_time_ns
    };
    if (report.cpu_utilization_valid)
        request.flags |= NEXUS_APP_GAME_TELEMETRY_CPU_VALID;
    if (report.frame_count != 0U)
        request.flags |= NEXUS_APP_GAME_TELEMETRY_FRAME_TIMING_VALID;
    if (report.loading_time_valid)
        request.flags |= NEXUS_APP_GAME_TELEMETRY_LOADING_TIME_VALID;

    return paging_copy_to_user(user_telemetry, &request, sizeof(request))
        ? 0 : -NEXUS_EFAULT;
}

int64_t usermode_sys_sleep_ticks(uint64_t ticks) {
    /* Keep the syscall limit synchronized with the public native SDK ABI. */
    if (ticks > NEXUS_APP_MAX_SLEEP_TICKS) return -NEXUS_EINVAL;
    if (ticks == 0U) return 0;

    /*
     * A syscall runs on the caller's kernel execution context. Blocking that
     * context lets other Nexus kernel workers run, then the timer wakeup
     * resumes this syscall with the original interrupt state preserved.
     */
    return scheduler_sleep_ticks(ticks) ? 0 : -NEXUS_EINVAL;
}
