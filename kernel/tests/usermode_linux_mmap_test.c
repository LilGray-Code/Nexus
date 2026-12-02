#include "usermode.h"

#include "syscall.h"
#include "vfs.h"

#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define TEST_FILE_SIZE 10000U
#define TEST_FILE_NAME "SAMPLE.DAT"

static uint8_t test_file[TEST_FILE_SIZE];
static bool test_copy_to_user_allowed = true;
static bool test_read_fail_enabled;
static uint32_t test_read_calls;
static uint32_t test_fail_on_read_call;
static char serial_capture[256U];
static size_t serial_capture_length;

void serial_write_n(const char *text, size_t length) {
    if (text == NULL) return;
    size_t available = sizeof(serial_capture) - serial_capture_length;
    if (length > available) length = available;
    memcpy(serial_capture + serial_capture_length, text, length);
    serial_capture_length += length;
}
void serial_write(const char *text) {
    if (text != NULL) serial_write_n(text, strlen(text));
}

size_t vfs_root_entry_count(void) { return 2U; }

bool vfs_root_entry(size_t index, struct nexus_vfs_dirent *entry) {
    if (entry == NULL || index >= 2U) return false;
    *entry = (struct nexus_vfs_dirent){0};
    if (index == 0U) {
        memcpy(entry->name, "SAMPLE.DAT", sizeof("SAMPLE.DAT"));
        entry->type = NEXUS_VFS_FILE;
        entry->size = TEST_FILE_SIZE;
        return true;
    }
    memcpy(entry->name, "SUBDIR", sizeof("SUBDIR"));
    entry->type = NEXUS_VFS_DIRECTORY;
    entry->size = 0U;
    return true;
}

bool vfs_current_path(char *buffer, size_t capacity) {
    if (buffer == NULL || capacity < 2U) return false;
    buffer[0] = '/';
    buffer[1] = '\0';
    return true;
}

bool vfs_has_filesystem(void) { return true; }

bool vfs_open_readonly(const char *name, struct nexus_vfs_file *file) {
    if (name == NULL || file == NULL || strcmp(name, TEST_FILE_NAME) != 0)
        return false;
    *file = (struct nexus_vfs_file){0};
    file->filesystem_entry = test_file;
    file->open = true;
    return true;
}

bool vfs_file_size(const struct nexus_vfs_file *file, uint32_t *size) {
    if (file == NULL || size == NULL || !file->open ||
        file->filesystem_entry != test_file)
        return false;
    *size = TEST_FILE_SIZE;
    return true;
}

bool vfs_read(struct nexus_vfs_file *file, void *buffer,
              size_t requested, size_t *bytes_read) {
    if (file == NULL || buffer == NULL || bytes_read == NULL ||
        !file->open || file->filesystem_entry != test_file)
        return false;
    ++test_read_calls;
    if (test_read_fail_enabled &&
        test_read_calls >= test_fail_on_read_call)
        return false;
    if (file->offset > TEST_FILE_SIZE) return false;
    size_t amount = requested;
    const size_t remaining = TEST_FILE_SIZE - file->offset;
    if (amount > remaining) amount = remaining;
    memcpy(buffer, test_file + file->offset, amount);
    file->offset += (uint32_t)amount;
    *bytes_read = amount;
    return true;
}

void vfs_close(struct nexus_vfs_file *file) {
    if (file != NULL) file->open = false;
}

bool paging_copy_from_user(void *destination, uint64_t source,
                           size_t length) {
    if (destination == NULL || source == 0U) return false;
    memcpy(destination, (const void *)(uintptr_t)source, length);
    return true;
}

bool paging_copy_to_user(uint64_t destination, const void *source,
                         size_t length) {
    if (!test_copy_to_user_allowed || destination == 0U || source == NULL)
        return false;
    memcpy((void *)(uintptr_t)destination, source, length);
    return true;
}

bool paging_user_range_writable(uint64_t destination, size_t length) {
    return test_copy_to_user_allowed && destination != 0U && length != 0U;
}

static void fill_test_file(void) {
    for (size_t i = 0U; i < sizeof(test_file); ++i)
        test_file[i] = (uint8_t)((i * 37U + (i >> 3) + 11U) & 0xFFU);
}

static int64_t open_test_descriptor(void) {
    char name[] = TEST_FILE_NAME;
    return usermode_sys_open((uint64_t)(uintptr_t)name);
}

static void assert_mapping_matches(uint64_t file_offset,
                                   const uint8_t *mapping,
                                   size_t length) {
    for (size_t i = 0U; i < length; ++i)
        assert(mapping[i] == test_file[file_offset + i]);
}

static void test_eager_private_file_mapping_and_offset_preservation(void) {
    uint8_t mapping[5000U];
    memset(mapping, 0xCC, sizeof(mapping));
    const int64_t descriptor = open_test_descriptor();
    assert(descriptor == 3);

    /* A two-chunk copy must reproduce bytes and leave the fd offset intact. */
    assert(usermode_sys_mmap_file((uint64_t)descriptor, 4096U,
        (uint64_t)(uintptr_t)mapping, sizeof(mapping)) ==
        (int64_t)sizeof(mapping));
    assert_mapping_matches(4096U, mapping, sizeof(mapping));

    /* The next ordinary read still begins at offset zero. */
    uint8_t first_byte = 0U;
    assert(usermode_sys_read((uint64_t)descriptor,
        (uint64_t)(uintptr_t)&first_byte, 1U) == 1);
    assert(first_byte == test_file[0]);
    assert(usermode_sys_close((uint64_t)descriptor) == 0);
}

static void test_shared_open_file_descriptions_and_fcntl(void) {
    char name[] = TEST_FILE_NAME;
    const int64_t original = usermode_sys_open_flags(
        (uint64_t)(uintptr_t)name, true);
    assert(original == 3);
    assert(usermode_sys_fcntl((uint64_t)original, 1U, 0U) == 1);
    assert(usermode_sys_fcntl((uint64_t)original, 3U, 0U) == 0);
    assert(usermode_sys_fcntl((uint64_t)original, 2U, 0U) == 0);
    assert(usermode_sys_fcntl((uint64_t)original, 1U, 0U) == 0);
    assert(usermode_sys_fcntl((uint64_t)original, 4U, 0U) == 0);
    assert(usermode_sys_fcntl((uint64_t)original, 4U, 0x800U) ==
           -NEXUS_EINVAL);

    const int64_t duplicate = usermode_sys_fcntl(
        (uint64_t)original, 0U, 4U); /* F_DUPFD, minimum descriptor 4 */
    assert(duplicate == 4);
    assert(usermode_sys_fcntl((uint64_t)duplicate, 1U, 0U) == 0);

    uint8_t a = 0U, b = 0U, c = 0U;
    assert(usermode_sys_read((uint64_t)original,
        (uint64_t)(uintptr_t)&a, 1U) == 1);
    assert(usermode_sys_read((uint64_t)duplicate,
        (uint64_t)(uintptr_t)&b, 1U) == 1);
    assert(a == test_file[0] && b == test_file[1]);

    const int64_t cloexec_duplicate = usermode_sys_fcntl(
        (uint64_t)duplicate, 1030U, 5U); /* F_DUPFD_CLOEXEC */
    assert(cloexec_duplicate == 5);
    assert(usermode_sys_fcntl((uint64_t)cloexec_duplicate, 1U, 0U) == 1);

    /* Closing one descriptor must not close the shared file description. */
    assert(usermode_sys_close((uint64_t)original) == 0);
    assert(usermode_sys_read((uint64_t)duplicate,
        (uint64_t)(uintptr_t)&c, 1U) == 1);
    assert(c == test_file[2]);

    assert(usermode_sys_close((uint64_t)duplicate) == 0);
    assert(usermode_sys_read((uint64_t)cloexec_duplicate,
        (uint64_t)(uintptr_t)&c, 1U) == 1);
    assert(c == test_file[3]);
    assert(usermode_sys_close((uint64_t)cloexec_duplicate) == 0);
    assert(usermode_sys_fcntl((uint64_t)cloexec_duplicate, 1U, 0U) ==
           -NEXUS_EBADF);
}

struct test_linux_dirent64 {
    uint64_t inode;
    int64_t offset;
    uint16_t record_length;
    uint8_t type;
    char name[1];
} __attribute__((packed));

static void test_getdents64_directory_handles_and_shared_cursor(void) {
    char dot[] = ".";
    int64_t directory_fd = usermode_sys_open_directory(
        (uint64_t)(uintptr_t)dot, true);
    assert(directory_fd == 3);
    assert(usermode_sys_fcntl((uint64_t)directory_fd, 3U, 0U) ==
           (int64_t)0x10000U); /* O_RDONLY | O_DIRECTORY */

    uint8_t output[256U] = {0};
    assert(usermode_sys_getdents64((uint64_t)directory_fd,
        (uint64_t)(uintptr_t)output, 1U) == -NEXUS_EINVAL);
    assert(usermode_sys_lseek((uint64_t)directory_fd, 0U, 1U) == 0);

    /* First record "." fits; cursor then advances for every duplicate fd. */
    const int64_t one_record = usermode_sys_getdents64(
        (uint64_t)directory_fd, (uint64_t)(uintptr_t)output, 24U);
    assert(one_record == 24);
    const struct test_linux_dirent64 *first =
        (const struct test_linux_dirent64 *)(const void *)output;
    assert(first->inode == 1U && first->offset == 1 &&
           first->record_length == 24U && first->type == 4U &&
           strcmp(first->name, ".") == 0);

    const int64_t duplicate = usermode_sys_dup((uint64_t)directory_fd);
    assert(duplicate == 4);
    memset(output, 0, sizeof(output));
    const int64_t second_record = usermode_sys_getdents64(
        (uint64_t)duplicate, (uint64_t)(uintptr_t)output, 24U);
    assert(second_record == 24);
    const struct test_linux_dirent64 *second =
        (const struct test_linux_dirent64 *)(const void *)output;
    assert(second->inode == 1U && second->offset == 2 &&
           second->record_length == 24U && second->type == 4U &&
           strcmp(second->name, "..") == 0);

    /* Directory handles reject read(2) and fstat reports S_IFDIR. */
    uint8_t one = 0U;
    assert(usermode_sys_read((uint64_t)duplicate,
        (uint64_t)(uintptr_t)&one, 1U) == -NEXUS_EISDIR);
    struct {
        uint64_t device, inode, link_count;
        uint32_t mode, user_id, group_id, pad;
        uint64_t special_device;
        int64_t size, block_size, blocks;
        uint64_t tail[9];
    } stat_value;
    assert(usermode_sys_fstat((uint64_t)duplicate,
        (uint64_t)(uintptr_t)&stat_value) == 0);
    assert(stat_value.mode == 0040555U && stat_value.link_count == 2U);

    memset(output, 0, sizeof(output));
    const int64_t rest = usermode_sys_getdents64(
        (uint64_t)duplicate, (uint64_t)(uintptr_t)output,
        sizeof(output));
    assert(rest > 0);
    const struct test_linux_dirent64 *third =
        (const struct test_linux_dirent64 *)(const void *)output;
    assert(third->type == 8U && strcmp(third->name, "SAMPLE.DAT") == 0);
    const size_t third_len = third->record_length;
    const struct test_linux_dirent64 *fourth =
        (const struct test_linux_dirent64 *)(const void *)(output + third_len);
    assert(fourth->type == 4U && strcmp(fourth->name, "SUBDIR") == 0);

    /* Seeking to cookie zero restarts enumeration through either duplicate. */
    assert(usermode_sys_lseek((uint64_t)duplicate, 0U, 0U) == 0);
    memset(output, 0, sizeof(output));
    assert(usermode_sys_getdents64((uint64_t)duplicate,
        (uint64_t)(uintptr_t)output, 24U) == 24);
    first = (const struct test_linux_dirent64 *)(const void *)output;
    assert(strcmp(first->name, ".") == 0);

    assert(usermode_sys_close((uint64_t)directory_fd) == 0);
    assert(usermode_sys_getdents64((uint64_t)duplicate,
        (uint64_t)(uintptr_t)output, 24U) == 24);
    assert(usermode_sys_close((uint64_t)duplicate) == 0);
    assert(usermode_sys_getdents64((uint64_t)duplicate,
        (uint64_t)(uintptr_t)output, sizeof(output)) == -NEXUS_EBADF);
}

static void test_statx_returns_only_known_vfs_metadata(void) {
    char name[] = TEST_FILE_NAME;
    struct {
        uint32_t mask, block_size;
        uint64_t attributes;
        uint32_t link_count, user_id, group_id;
        uint16_t mode, reserved0;
        uint64_t inode, size, blocks, attributes_mask;
        uint8_t timestamps_and_tail[256U - 64U];
    } value;
    memset(&value, 0xA5, sizeof(value));

    assert(usermode_sys_statx((uint64_t)(int64_t)-100,
        (uint64_t)(uintptr_t)name, 0U, 0xFFFU,
        (uint64_t)(uintptr_t)&value) == 0);
    assert(value.mask == 0x71FU);
    assert(value.block_size == 4096U);
    assert(value.link_count == 1U && value.user_id == 0U &&
           value.group_id == 0U);
    assert(value.mode == 0100444U);
    assert(value.inode != 0U);
    assert(value.size == TEST_FILE_SIZE);
    assert(value.blocks == (TEST_FILE_SIZE + 511U) / 512U);
    assert(value.attributes_mask == 0U);

    /* Timestamp fields are zero and their availability bits are clear. */
    const uint32_t timestamp_mask =
        0x20U | 0x40U | 0x80U | 0x800U;
    assert((value.mask & timestamp_mask) == 0U);
    const uint8_t *bytes = (const uint8_t *)&value;
    for (size_t i = 64U; i < sizeof(value); ++i)
        assert(bytes[i] == 0U);

    assert(usermode_sys_statx(3U, (uint64_t)(uintptr_t)name,
        0U, 0x7FFU, (uint64_t)(uintptr_t)&value) == -NEXUS_EINVAL);
    assert(usermode_sys_statx((uint64_t)(int64_t)-100,
        (uint64_t)(uintptr_t)name, 0x100U, 0x7FFU,
        (uint64_t)(uintptr_t)&value) == -NEXUS_EINVAL);
    assert(usermode_sys_statx((uint64_t)(int64_t)-100,
        (uint64_t)(uintptr_t)name, 0U, 0x80000000U,
        (uint64_t)(uintptr_t)&value) == -NEXUS_EINVAL);
}
static void test_pread64_and_readv_preserve_expected_offsets(void) {
    const int64_t descriptor = open_test_descriptor();
    assert(descriptor == 3);
    uint8_t pread_buffer[5U] = {0};
    assert(usermode_sys_pread64((uint64_t)descriptor,
        (uint64_t)(uintptr_t)pread_buffer, sizeof(pread_buffer), 4096U) == 5);
    for (size_t i = 0U; i < sizeof(pread_buffer); ++i)
        assert(pread_buffer[i] == test_file[4096U + i]);

    /* pread64 never changes the descriptor's shared sequential offset. */
    uint8_t first = 0U;
    assert(usermode_sys_read((uint64_t)descriptor,
        (uint64_t)(uintptr_t)&first, 1U) == 1);
    assert(first == test_file[0]);

    struct test_iovec { uint64_t base; uint64_t length; };
    uint8_t part_a[2U] = {0}, part_b[3U] = {0};
    struct test_iovec vectors[2] = {
        {(uint64_t)(uintptr_t)part_a, sizeof(part_a)},
        {(uint64_t)(uintptr_t)part_b, sizeof(part_b)}
    };
    assert(usermode_sys_readv((uint64_t)descriptor,
        (uint64_t)(uintptr_t)vectors, 2U) == 5);
    assert(part_a[0] == test_file[1] && part_a[1] == test_file[2]);
    assert(part_b[0] == test_file[3] && part_b[1] == test_file[4] &&
           part_b[2] == test_file[5]);

    assert(usermode_sys_readv((uint64_t)descriptor,
        (uint64_t)(uintptr_t)vectors, 17U) == -NEXUS_EINVAL);
    assert(usermode_sys_close((uint64_t)descriptor) == 0);
}

static void test_writev_emits_vectors_in_order(void) {
    char one[] = "Nexus ";
    char two[] = "native I/O";
    struct test_iovec { uint64_t base; uint64_t length; };
    struct test_iovec vectors[2] = {
        {(uint64_t)(uintptr_t)one, sizeof(one) - 1U},
        {(uint64_t)(uintptr_t)two, sizeof(two) - 1U}
    };
    serial_capture_length = 0U;
    assert(usermode_sys_writev(1U, (uint64_t)(uintptr_t)vectors, 2U) ==
           (int64_t)(sizeof(one) + sizeof(two) - 2U));
    char output[64U] = {0};
    bool truncated = false;
    const size_t output_length = usermode_console_output_copy(
        output, sizeof(output), &truncated);
    assert(!truncated);
    assert(output_length == sizeof(one) + sizeof(two) - 2U);
    assert(memcmp(output, "Nexus native I/O", output_length) == 0);
    assert(usermode_sys_writev(3U, (uint64_t)(uintptr_t)vectors, 2U) ==
           -NEXUS_EBADF);
    assert(usermode_sys_writev(1U, (uint64_t)(uintptr_t)vectors, 17U) ==
           -NEXUS_EINVAL);
}

static void test_dup_dup2_and_dup3_share_open_file_description(void) {
    const int64_t original = open_test_descriptor();
    assert(original == 3);
    const int64_t duplicate = usermode_sys_dup((uint64_t)original);
    assert(duplicate == 4);
    const int64_t fixed = usermode_sys_dup2(
        (uint64_t)original, 6U, false, true);
    assert(fixed == 6);
    const int64_t cloexec = usermode_sys_dup2(
        (uint64_t)original, 7U, true, false);
    assert(cloexec == 7);
    assert(usermode_sys_dup2((uint64_t)original, 3U, false, false) ==
           -NEXUS_EINVAL);
    assert(usermode_sys_fcntl(7U, 1U, 0U) == 1);

    uint8_t a = 0U, b = 0U;
    assert(usermode_sys_read((uint64_t)original,
        (uint64_t)(uintptr_t)&a, 1U) == 1);
    assert(usermode_sys_read((uint64_t)duplicate,
        (uint64_t)(uintptr_t)&b, 1U) == 1);
    assert(a == test_file[0] && b == test_file[1]);

    /* dup2 atomically replaces a destination and keeps source alive. */
    assert(usermode_sys_dup2((uint64_t)duplicate, 6U, false, true) == 6);
    assert(usermode_sys_close((uint64_t)original) == 0);
    assert(usermode_sys_read(6U, (uint64_t)(uintptr_t)&a, 1U) == 1);
    assert(a == test_file[2]);

    assert(usermode_sys_close((uint64_t)duplicate) == 0);
    assert(usermode_sys_close(6U) == 0);
    assert(usermode_sys_read(7U, (uint64_t)(uintptr_t)&a, 1U) == 1);
    assert(a == test_file[3]);
    assert(usermode_sys_close(7U) == 0);
    assert(usermode_sys_close(7U) == -NEXUS_EBADF);
}

static void test_invalid_bounds_and_descriptor_are_rejected(void) {
    uint8_t mapping[64U] = {0};
    int64_t descriptor = open_test_descriptor();
    assert(descriptor == 3);
    assert(usermode_sys_mmap_file(99U, 0U,
        (uint64_t)(uintptr_t)mapping, sizeof(mapping)) == -NEXUS_EBADF);
    assert(usermode_sys_mmap_file((uint64_t)descriptor, 1U,
        (uint64_t)(uintptr_t)mapping, sizeof(mapping)) == -NEXUS_EINVAL);
    assert(usermode_sys_mmap_file((uint64_t)descriptor, 8192U,
        (uint64_t)(uintptr_t)mapping, 2000U) == -NEXUS_EFBIG);
    /* EOF is not page-aligned here, so Linux mmap's alignment rule wins. */
    assert(usermode_sys_mmap_file((uint64_t)descriptor, 10000U,
        (uint64_t)(uintptr_t)mapping, 1U) == -NEXUS_EINVAL);
    assert(usermode_sys_close((uint64_t)descriptor) == 0);
}

static void test_short_read_and_copy_fault_restore_file_offset(void) {
    uint8_t mapping[5000U] = {0};
    int64_t descriptor = open_test_descriptor();
    assert(descriptor == 3);

    test_read_calls = 0U;
    test_fail_on_read_call = 2U;
    test_read_fail_enabled = true;
    assert(usermode_sys_mmap_file((uint64_t)descriptor, 0U,
        (uint64_t)(uintptr_t)mapping, sizeof(mapping)) == -NEXUS_EIO);
    test_read_fail_enabled = false;

    uint8_t first_byte = 0U;
    assert(usermode_sys_read((uint64_t)descriptor,
        (uint64_t)(uintptr_t)&first_byte, 1U) == 1);
    assert(first_byte == test_file[0]);

    test_copy_to_user_allowed = false;
    assert(usermode_sys_mmap_file((uint64_t)descriptor, 0U,
        (uint64_t)(uintptr_t)mapping, 32U) == -NEXUS_EFAULT);
    test_copy_to_user_allowed = true;

    first_byte = 0U;
    assert(usermode_sys_lseek((uint64_t)descriptor, 0U, 0U) == 0);
    assert(usermode_sys_read((uint64_t)descriptor,
        (uint64_t)(uintptr_t)&first_byte, 1U) == 1);
    assert(first_byte == test_file[0]);
    assert(usermode_sys_close((uint64_t)descriptor) == 0);
}

int main(void) {
    fill_test_file();
    test_eager_private_file_mapping_and_offset_preservation();
    test_shared_open_file_descriptions_and_fcntl();
    test_statx_returns_only_known_vfs_metadata();
    test_getdents64_directory_handles_and_shared_cursor();
    test_pread64_and_readv_preserve_expected_offsets();
    test_writev_emits_vectors_in_order();
    test_dup_dup2_and_dup3_share_open_file_description();
    test_invalid_bounds_and_descriptor_are_rejected();
    test_short_read_and_copy_fault_restore_file_offset();
    puts("NEXUS LINUX FILE-BACKED PRIVATE MMAP TESTS PASSED");
    return 0;
}
