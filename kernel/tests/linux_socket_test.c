#include "linux_socket.h"

#include "net.h"
#include "paging.h"
#include "process.h"

#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

struct test_sockaddr_in {
    uint16_t family;
    uint8_t port_be[2];
    uint8_t address[4];
    uint8_t zero[8];
};

static uint32_t current_pid = 100U;
static bool tcp_connect_result = true;
static uint8_t tcp_connected_address[4];
static uint16_t tcp_connected_port;
static uint64_t tcp_connect_timeout;
static uint32_t tcp_connect_calls;
static uint32_t tcp_close_calls;
static uint8_t tcp_sent[4096U];
static size_t tcp_sent_length;
static uint8_t tcp_receive_data[4096U];
static size_t tcp_receive_length;
static enum nexus_tcp_receive_result tcp_receive_result =
    NEXUS_TCP_RECEIVE_DATA;

uint32_t process_current_pid(void) { return current_pid; }

bool paging_copy_from_user(void *destination, uint64_t source,
                           size_t length) {
    if (destination == NULL || source == 0U) return false;
    memcpy(destination, (const void *)(uintptr_t)source, length);
    return true;
}

bool paging_copy_to_user(uint64_t destination, const void *source,
                         size_t length) {
    if (destination == 0U || source == NULL) return false;
    memcpy((void *)(uintptr_t)destination, source, length);
    return true;
}

bool paging_user_range_writable(uint64_t destination, size_t length) {
    return destination != 0U && length != 0U;
}

bool net_tcp_connect(const uint8_t remote_ipv4[4], uint16_t remote_port,
                     uint64_t timeout_ticks) {
    ++tcp_connect_calls;
    memcpy(tcp_connected_address, remote_ipv4, sizeof(tcp_connected_address));
    tcp_connected_port = remote_port;
    tcp_connect_timeout = timeout_ticks;
    return tcp_connect_result;
}

bool net_tcp_send(const void *payload, uint16_t payload_length) {
    if (payload == NULL || payload_length > sizeof(tcp_sent)) return false;
    memcpy(tcp_sent, payload, payload_length);
    tcp_sent_length = payload_length;
    return true;
}

enum nexus_tcp_receive_result net_tcp_receive_wait(
    void *buffer, size_t capacity, uint64_t timeout_ticks, size_t *received) {
    (void)timeout_ticks;
    if (received == NULL || buffer == NULL) return NEXUS_TCP_RECEIVE_ERROR;
    *received = 0U;
    if (tcp_receive_result != NEXUS_TCP_RECEIVE_DATA)
        return tcp_receive_result;
    size_t amount = tcp_receive_length;
    if (amount > capacity) amount = capacity;
    memcpy(buffer, tcp_receive_data, amount);
    *received = amount;
    return NEXUS_TCP_RECEIVE_DATA;
}

void net_tcp_close(void) { ++tcp_close_calls; }

static struct test_sockaddr_in make_address(uint8_t last_octet) {
    struct test_sockaddr_in address = {0};
    address.family = 2U; /* AF_INET */
    address.port_be[0] = 0x01U;
    address.port_be[1] = 0xBBU; /* port 443 */
    address.address[0] = 192U;
    address.address[1] = 0U;
    address.address[2] = 2U;
    address.address[3] = last_octet;
    return address;
}

static void test_socket_creation_and_validation(void) {
    current_pid = 100U;
    assert(nexus_linux_socket_create(1U, 1U, 6U) == -97LL);
    assert(nexus_linux_socket_create(2U, 2U, 17U) == -22LL);
    assert(nexus_linux_socket_create(2U, 1U | 0x800U, 6U) == -95LL);
    assert(nexus_linux_socket_create(2U, 1U, 17U) == -93LL);

    const int64_t fd = nexus_linux_socket_create(2U, 1U, 6U);
    assert(fd == 11);
    assert(nexus_linux_socket_is_fd((uint64_t)fd));
    assert(!nexus_linux_socket_is_fd(10U));
    assert(!nexus_linux_socket_is_fd(19U));
}

static void test_connect_send_receive_and_address_validation(void) {
    const struct test_sockaddr_in address = make_address(9U);
    assert(nexus_linux_socket_connect(11U,
        (uint64_t)(uintptr_t)&address, sizeof(address)) == 0);
    assert(tcp_connect_calls == 1U);
    assert(tcp_connected_port == 443U);
    assert(tcp_connect_timeout == 300U);
    assert(memcmp(tcp_connected_address, address.address, 4U) == 0);

    assert(nexus_linux_socket_connect(11U,
        (uint64_t)(uintptr_t)&address, sizeof(address)) == -106LL);

    const char outgoing[] = "nexus TCP";
    assert(nexus_linux_socket_send(11U,
        (uint64_t)(uintptr_t)outgoing, sizeof(outgoing) - 1U,
        0x4000U) == (int64_t)(sizeof(outgoing) - 1U));
    assert(tcp_sent_length == sizeof(outgoing) - 1U);
    assert(memcmp(tcp_sent, outgoing, tcp_sent_length) == 0);
    assert(nexus_linux_socket_send(11U,
        (uint64_t)(uintptr_t)outgoing, 1U, 1U) == -95LL);

    memcpy(tcp_receive_data, "response", 8U);
    tcp_receive_length = 8U;
    tcp_receive_result = NEXUS_TCP_RECEIVE_DATA;
    char received[16] = {0};
    assert(nexus_linux_socket_recv(11U,
        (uint64_t)(uintptr_t)received, sizeof(received), 0U) == 8);
    assert(memcmp(received, "response", 8U) == 0);

    tcp_receive_result = NEXUS_TCP_RECEIVE_TIMEOUT;
    assert(nexus_linux_socket_recv(11U,
        (uint64_t)(uintptr_t)received, sizeof(received), 0U) == -11LL);
    tcp_receive_result = NEXUS_TCP_RECEIVE_EOF;
    assert(nexus_linux_socket_recv(11U,
        (uint64_t)(uintptr_t)received, sizeof(received), 0U) == 0);
    tcp_receive_result = NEXUS_TCP_RECEIVE_DATA;

    const struct test_sockaddr_in wrong_address = make_address(10U);
    assert(nexus_linux_socket_sendto(11U,
        (uint64_t)(uintptr_t)outgoing, 1U, 0U,
        (uint64_t)(uintptr_t)&wrong_address,
        sizeof(wrong_address)) == -106LL);

    struct test_sockaddr_in peer = {0};
    uint32_t peer_length = sizeof(peer);
    assert(nexus_linux_socket_recvfrom(11U,
        (uint64_t)(uintptr_t)received, sizeof(received), 0U,
        (uint64_t)(uintptr_t)&peer,
        (uint64_t)(uintptr_t)&peer_length) == 8);
    assert(peer_length == sizeof(peer));
    assert(peer.family == 2U);
    assert(peer.port_be[0] == address.port_be[0] &&
           peer.port_be[1] == address.port_be[1]);
    assert(memcmp(peer.address, address.address, 4U) == 0);
}

static void test_socket_options_stat_and_duplication(void) {
    int32_t option = 0;
    uint32_t option_length = sizeof(option);
    assert(nexus_linux_socket_getsockopt(11U, 1U, 3U,
        (uint64_t)(uintptr_t)&option,
        (uint64_t)(uintptr_t)&option_length) == 0);
    assert(option == 1 && option_length == sizeof(option));
    assert(nexus_linux_socket_getsockopt(11U, 1U, 0x7FFFU,
        (uint64_t)(uintptr_t)&option,
        (uint64_t)(uintptr_t)&option_length) == -92LL);
    assert(nexus_linux_socket_setsockopt(11U, 1U, 3U, 0U, 0U) == -95LL);

    struct {
        uint64_t device, inode, link_count;
        uint32_t mode, user_id, group_id, pad;
        uint64_t special_device;
        int64_t size, block_size, blocks;
        int64_t access_seconds; uint64_t access_nanoseconds;
        int64_t modify_seconds; uint64_t modify_nanoseconds;
        int64_t change_seconds; uint64_t change_nanoseconds;
        int64_t reserved[3];
    } stat_value;
    assert(sizeof(stat_value) == 144U);
    assert(nexus_linux_socket_fstat(11U,
        (uint64_t)(uintptr_t)&stat_value) == 0);
    assert(stat_value.mode == (0140000U | 0600U));

    const int64_t dupfd = nexus_linux_socket_dup(11U);
    assert(dupfd == 12);
    assert(nexus_linux_socket_fcntl(11U, 0U, 13U) == 13);
    assert(nexus_linux_socket_fcntl(11U, 0U, 99U) == -24LL);
    assert(nexus_linux_socket_fcntl(11U, 1030U, 14U) == 14);
    assert(nexus_linux_socket_fcntl(14U, 1U, 0U) == 1);
    assert(nexus_linux_socket_fcntl(11U, 1U, 0U) == 0);
    assert(nexus_linux_socket_dup2(11U, 15U, true, false) == 15);
    assert(nexus_linux_socket_fcntl(15U, 1U, 0U) == 1);
    assert(nexus_linux_socket_dup2(11U, 11U, false, true) == 11);
    assert(nexus_linux_socket_dup2(11U, 11U, false, false) == -22LL);

    assert(nexus_linux_socket_close(11U) == 0);
    assert(nexus_linux_socket_is_fd(12U));
    assert(tcp_close_calls == 0U);
    assert(nexus_linux_socket_close(12U) == 0);
    assert(nexus_linux_socket_close(13U) == 0);
    assert(nexus_linux_socket_close(14U) == 0);
    assert(tcp_close_calls == 0U);
    assert(nexus_linux_socket_close(15U) == 0);
    assert(tcp_close_calls == 1U);
}

static void test_process_cleanup_does_not_remove_other_process_sockets(void) {
    current_pid = 200U;
    const int64_t first = nexus_linux_socket_create(2U, 1U, 6U);
    assert(first == 11);
    current_pid = 201U;
    const int64_t second = nexus_linux_socket_create(2U, 1U, 6U);
    assert(second == 12);
    assert(!nexus_linux_socket_is_fd(11U));
    assert(nexus_linux_socket_is_fd(12U));

    nexus_linux_socket_process_remove(200U);
    assert(!nexus_linux_socket_is_fd(11U));
    assert(nexus_linux_socket_is_fd(12U));
    assert(nexus_linux_socket_close(12U) == 0);
    nexus_linux_socket_process_remove(201U);
}

int main(void) {
    test_socket_creation_and_validation();
    test_connect_send_receive_and_address_validation();
    test_socket_options_stat_and_duplication();
    test_process_cleanup_does_not_remove_other_process_sockets();
    puts("NEXUS LINUX IPV4 TCP SOCKET TESTS PASSED");
    return 0;
}
