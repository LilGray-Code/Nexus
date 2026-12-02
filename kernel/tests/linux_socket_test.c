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

static uint64_t fake_timer_ticks;
static uint8_t udp_sent_payload[1400U];
static size_t udp_sent_length;
static uint8_t udp_sent_destination[4];
static uint16_t udp_sent_source_port;
static uint16_t udp_sent_destination_port;
static bool udp_send_result = true;
struct udp_test_datagram {
    uint8_t source_address[4];
    uint16_t source_port;
    uint16_t length;
    uint8_t payload[1400U];
};
static struct udp_test_datagram udp_mock_queue[8U];
static size_t udp_mock_count;
static uint16_t udp_last_receive_port;
static uint8_t local_ipv4[4] = {192U, 0U, 2U, 10U};

static uint64_t fake_timer_ticks;
static uint8_t udp_sent_payload[1400U];
static size_t udp_sent_length;
static uint8_t udp_sent_destination[4];
static uint16_t udp_sent_source_port;
static uint16_t udp_sent_destination_port;
static bool udp_send_result = true;
struct udp_test_datagram {
    uint8_t source_address[4];
    uint16_t source_port;
    uint16_t length;
    uint8_t payload[1400U];
};
static struct udp_test_datagram udp_mock_queue[8U];
static size_t udp_mock_count;
static uint16_t udp_last_receive_port;
static uint8_t local_ipv4[4] = {192U, 0U, 2U, 10U};

uint32_t process_current_pid(void) { return current_pid; }

uint64_t timer_ticks(void) { return ++fake_timer_ticks; }

bool net_get_info(struct nexus_net_info *info) {
    if (info == NULL) return false;
    *info = (struct nexus_net_info){0};
    info->link_up = true;
    info->ipv4_configured = true;
    memcpy(info->ipv4, local_ipv4, sizeof(info->ipv4));
    return true;
}

bool net_udp_send(const uint8_t destination_ipv4[4],
                  uint16_t source_port, uint16_t destination_port,
                  const void *payload, uint16_t payload_length) {
    if (destination_ipv4 == NULL ||
        payload_length > sizeof(udp_sent_payload) ||
        (payload_length != 0U && payload == NULL) || !udp_send_result)
        return false;
    memcpy(udp_sent_destination, destination_ipv4, 4U);
    udp_sent_source_port = source_port;
    udp_sent_destination_port = destination_port;
    udp_sent_length = payload_length;
    if (payload_length != 0U)
        memcpy(udp_sent_payload, payload, payload_length);
    return true;
}

enum nexus_udp_receive_result net_udp_receive_wait(
    uint16_t local_port, void *buffer, size_t capacity,
    uint64_t timeout_ticks, uint8_t source_ipv4[4],
    uint16_t *source_port, size_t *received) {
    (void)timeout_ticks;
    udp_last_receive_port = local_port;
    if (source_ipv4 == NULL || source_port == NULL || received == NULL ||
        (capacity != 0U && buffer == NULL))
        return NEXUS_UDP_RECEIVE_ERROR;
    *received = 0U;
    if (udp_mock_count == 0U) return NEXUS_UDP_RECEIVE_TIMEOUT;
    const struct udp_test_datagram entry = udp_mock_queue[0];
    for (size_t i = 1U; i < udp_mock_count; ++i)
        udp_mock_queue[i - 1U] = udp_mock_queue[i];
    --udp_mock_count;
    size_t amount = entry.length;
    if (amount > capacity) amount = capacity;
    if (amount != 0U) memcpy(buffer, entry.payload, amount);
    memcpy(source_ipv4, entry.source_address, 4U);
    *source_port = entry.source_port;
    *received = amount;
    return NEXUS_UDP_RECEIVE_DATA;
}

static void queue_udp_mock(const uint8_t source[4], uint16_t port,
                           const void *payload, size_t length) {
    assert(udp_mock_count < 8U && length <= 1400U);
    struct udp_test_datagram *entry = &udp_mock_queue[udp_mock_count++];
    memset(entry, 0, sizeof(*entry));
    memcpy(entry->source_address, source, 4U);
    entry->source_port = port;
    entry->length = (uint16_t)length;
    if (length != 0U) memcpy(entry->payload, payload, length);
}

uint64_t timer_ticks(void) { return ++fake_timer_ticks; }

bool net_get_info(struct nexus_net_info *info) {
    if (info == NULL) return false;
    *info = (struct nexus_net_info){0};
    info->link_up = true;
    info->ipv4_configured = true;
    memcpy(info->ipv4, local_ipv4, sizeof(info->ipv4));
    return true;
}

bool net_udp_send(const uint8_t destination_ipv4[4],
                  uint16_t source_port, uint16_t destination_port,
                  const void *payload, uint16_t payload_length) {
    if (destination_ipv4 == NULL || payload_length > sizeof(udp_sent_payload) ||
        (payload_length != 0U && payload == NULL) || !udp_send_result)
        return false;
    memcpy(udp_sent_destination, destination_ipv4, 4U);
    udp_sent_source_port = source_port;
    udp_sent_destination_port = destination_port;
    udp_sent_length = payload_length;
    if (payload_length != 0U)
        memcpy(udp_sent_payload, payload, payload_length);
    return true;
}

enum nexus_udp_receive_result net_udp_receive_wait(
    uint16_t local_port, void *buffer, size_t capacity,
    uint64_t timeout_ticks, uint8_t source_ipv4[4],
    uint16_t *source_port, size_t *received) {
    (void)timeout_ticks;
    udp_last_receive_port = local_port;
    if (source_ipv4 == NULL || source_port == NULL || received == NULL ||
        (capacity != 0U && buffer == NULL))
        return NEXUS_UDP_RECEIVE_ERROR;
    *received = 0U;
    if (udp_mock_count == 0U) return NEXUS_UDP_RECEIVE_TIMEOUT;
    const struct udp_test_datagram entry = udp_mock_queue[0];
    for (size_t i = 1U; i < udp_mock_count; ++i)
        udp_mock_queue[i - 1U] = udp_mock_queue[i];
    --udp_mock_count;
    size_t amount = entry.length;
    if (amount > capacity) amount = capacity;
    if (amount != 0U) memcpy(buffer, entry.payload, amount);
    memcpy(source_ipv4, entry.source_address, 4U);
    *source_port = entry.source_port;
    *received = amount;
    return NEXUS_UDP_RECEIVE_DATA;
}

static void queue_udp_mock(const uint8_t source[4], uint16_t port,
                           const void *payload, size_t length) {
    assert(udp_mock_count < 8U && length <= 1400U);
    struct udp_test_datagram *entry = &udp_mock_queue[udp_mock_count++];
    memset(entry, 0, sizeof(*entry));
    memcpy(entry->source_address, source, 4U);
    entry->source_port = port;
    entry->length = (uint16_t)length;
    if (length != 0U) memcpy(entry->payload, payload, length);
}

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

static void test_udp_socket_bind_send_recv_and_descriptor_dup(void) {
    current_pid = 300U;
    udp_mock_count = 0U;
    udp_send_result = true;
    const int64_t fd = nexus_linux_socket_create(2U, 2U, 17U);
    assert(fd == 11);
    assert(nexus_linux_socket_is_fd((uint64_t)fd));

    struct test_sockaddr_in local = {0};
    local.family = 2U;
    local.port_be[0] = 0x13U;
    local.port_be[1] = 0x89U; /* 5001 */
    assert(nexus_linux_socket_bind((uint64_t)fd,
        (uint64_t)(uintptr_t)&local, sizeof(local)) == 0);
    assert(nexus_linux_socket_bind((uint64_t)fd,
        (uint64_t)(uintptr_t)&local, sizeof(local)) == -22LL);

    const int64_t duplicate = nexus_linux_socket_dup((uint64_t)fd);
    assert(duplicate == 12);
    const int64_t connected = nexus_linux_socket_connect(
        (uint64_t)duplicate,
        (uint64_t)(uintptr_t)&(struct test_sockaddr_in){
            .family = 2U, .port_be = {0U, 53U},
            .address = {8U, 8U, 8U, 8U}
        }, sizeof(struct test_sockaddr_in));
    assert(connected == 0);

    const char query[] = "udp-packet";
    assert(nexus_linux_socket_send((uint64_t)duplicate,
        (uint64_t)(uintptr_t)query, sizeof(query) - 1U, 0U) ==
        (int64_t)(sizeof(query) - 1U));
    assert(udp_sent_source_port == 5001U);
    assert(udp_sent_destination_port == 53U);
    assert(memcmp(udp_sent_destination, (uint8_t[]){8U,8U,8U,8U}, 4U) == 0);
    assert(udp_sent_length == sizeof(query) - 1U);
    assert(memcmp(udp_sent_payload, query, udp_sent_length) == 0);

    /* A connected UDP socket ignores datagrams from other peers. */
    queue_udp_mock((uint8_t[]){1U,1U,1U,1U}, 53U, "bad", 3U);
    queue_udp_mock((uint8_t[]){8U,8U,8U,8U}, 53U, "good", 4U);
    char response[8] = {0};
    struct test_sockaddr_in peer = {0};
    uint32_t peer_length = sizeof(peer);
    assert(nexus_linux_socket_recvfrom((uint64_t)fd,
        (uint64_t)(uintptr_t)response, sizeof(response), 0U,
        (uint64_t)(uintptr_t)&peer,
        (uint64_t)(uintptr_t)&peer_length) == 4);
    assert(memcmp(response, "good", 4U) == 0);
    assert(udp_last_receive_port == 5001U);
    assert(peer_length == sizeof(peer) && peer.family == 2U);
    assert(peer.port_be[1] == 53U &&
           memcmp(peer.address, (uint8_t[]){8U,8U,8U,8U}, 4U) == 0);

    int32_t socket_type = 0;
    uint32_t option_length = sizeof(socket_type);
    assert(nexus_linux_socket_getsockopt((uint64_t)fd, 1U, 3U,
        (uint64_t)(uintptr_t)&socket_type,
        (uint64_t)(uintptr_t)&option_length) == 0);
    assert(socket_type == 2);

    /* A second socket can bind an ephemeral port and use sendto(). */
    const int64_t unconnected = nexus_linux_socket_create(2U, 2U, 0U);
    assert(unconnected == 13);
    struct test_sockaddr_in remote = {
        .family = 2U, .port_be = {0x00U, 53U},
        .address = {1U, 1U, 1U, 1U}
    };
    assert(nexus_linux_socket_sendto((uint64_t)unconnected,
        (uint64_t)(uintptr_t)query, sizeof(query) - 1U, 0U,
        (uint64_t)(uintptr_t)&remote, sizeof(remote)) ==
        (int64_t)(sizeof(query) - 1U));
    assert(udp_sent_source_port >= 49152U);
    assert(udp_sent_destination_port == 53U);

    /* bind rejects non-local addresses and duplicate local ports. */
    const int64_t conflict = nexus_linux_socket_create(2U, 2U, 17U);
    assert(conflict == 14);
    assert(nexus_linux_socket_bind((uint64_t)conflict,
        (uint64_t)(uintptr_t)&local, sizeof(local)) == -98LL);
    struct test_sockaddr_in nonlocal = local;
    nonlocal.port_be[0] = 0U; nonlocal.port_be[1] = 0U;
    nonlocal.address[0] = 203U; nonlocal.address[1] = 0U;
    nonlocal.address[2] = 113U; nonlocal.address[3] = 7U;
    assert(nexus_linux_socket_bind((uint64_t)conflict,
        (uint64_t)(uintptr_t)&nonlocal, sizeof(nonlocal)) == -99LL);

    assert(nexus_linux_socket_close((uint64_t)fd) == 0);
    assert(nexus_linux_socket_is_fd((uint64_t)duplicate));
    assert(nexus_linux_socket_close((uint64_t)duplicate) == 0);
    assert(nexus_linux_socket_close((uint64_t)unconnected) == 0);
    assert(nexus_linux_socket_close((uint64_t)conflict) == 0);
}

static void test_udp_socket_bind_send_recv_and_descriptor_dup(void) {
    current_pid = 300U;
    udp_mock_count = 0U;
    udp_send_result = true;
    const int64_t fd = nexus_linux_socket_create(2U, 2U, 17U);
    assert(fd == 11);
    assert(nexus_linux_socket_is_fd((uint64_t)fd));

    struct test_sockaddr_in local = {0};
    local.family = 2U;
    local.port_be[0] = 0x13U;
    local.port_be[1] = 0x89U; /* 5001 */
    assert(nexus_linux_socket_bind((uint64_t)fd,
        (uint64_t)(uintptr_t)&local, sizeof(local)) == 0);
    assert(nexus_linux_socket_bind((uint64_t)fd,
        (uint64_t)(uintptr_t)&local, sizeof(local)) == -22LL);

    const int64_t duplicate = nexus_linux_socket_dup((uint64_t)fd);
    assert(duplicate == 12);
    const struct test_sockaddr_in remote = {
        .family = 2U, .port_be = {0U, 53U},
        .address = {8U, 8U, 8U, 8U}
    };
    assert(nexus_linux_socket_connect((uint64_t)duplicate,
        (uint64_t)(uintptr_t)&remote, sizeof(remote)) == 0);

    const char query[] = "udp-packet";
    assert(nexus_linux_socket_send((uint64_t)duplicate,
        (uint64_t)(uintptr_t)query, sizeof(query) - 1U, 0U) ==
        (int64_t)(sizeof(query) - 1U));
    assert(udp_sent_source_port == 5001U);
    assert(udp_sent_destination_port == 53U);
    assert(memcmp(udp_sent_destination, (uint8_t[]){8U,8U,8U,8U}, 4U) == 0);
    assert(udp_sent_length == sizeof(query) - 1U);
    assert(memcmp(udp_sent_payload, query, udp_sent_length) == 0);

    /* Connected UDP sockets discard datagrams from non-peer source addresses. */
    queue_udp_mock((uint8_t[]){1U,1U,1U,1U}, 53U, "bad", 3U);
    queue_udp_mock((uint8_t[]){8U,8U,8U,8U}, 53U, "good", 4U);
    char response[8] = {0};
    struct test_sockaddr_in peer = {0};
    uint32_t peer_length = sizeof(peer);
    assert(nexus_linux_socket_recvfrom((uint64_t)fd,
        (uint64_t)(uintptr_t)response, sizeof(response), 0U,
        (uint64_t)(uintptr_t)&peer,
        (uint64_t)(uintptr_t)&peer_length) == 4);
    assert(memcmp(response, "good", 4U) == 0);
    assert(udp_last_receive_port == 5001U);
    assert(peer_length == sizeof(peer) && peer.family == 2U);
    assert(peer.port_be[1] == 53U &&
           memcmp(peer.address, (uint8_t[]){8U,8U,8U,8U}, 4U) == 0);

    int32_t socket_type = 0;
    uint32_t option_length = sizeof(socket_type);
    assert(nexus_linux_socket_getsockopt((uint64_t)fd, 1U, 3U,
        (uint64_t)(uintptr_t)&socket_type,
        (uint64_t)(uintptr_t)&option_length) == 0);
    assert(socket_type == 2);

    /* An unconnected UDP socket auto-binds ephemerally for sendto(). */
    const int64_t unconnected = nexus_linux_socket_create(2U, 2U, 0U);
    assert(unconnected == 13);
    const struct test_sockaddr_in unicast = {
        .family = 2U, .port_be = {0U, 53U},
        .address = {1U, 1U, 1U, 1U}
    };
    assert(nexus_linux_socket_sendto((uint64_t)unconnected,
        (uint64_t)(uintptr_t)query, sizeof(query) - 1U, 0U,
        (uint64_t)(uintptr_t)&unicast, sizeof(unicast)) ==
        (int64_t)(sizeof(query) - 1U));
    assert(udp_sent_source_port >= 49152U);
    assert(udp_sent_destination_port == 53U);

    /* A second socket cannot claim a port already bound by another socket. */
    const int64_t conflict = nexus_linux_socket_create(2U, 2U, 17U);
    assert(conflict == 14);
    assert(nexus_linux_socket_bind((uint64_t)conflict,
        (uint64_t)(uintptr_t)&local, sizeof(local)) == -98LL);
    struct test_sockaddr_in nonlocal = local;
    nonlocal.port_be[0] = 0U; nonlocal.port_be[1] = 0U;
    nonlocal.address[0] = 203U; nonlocal.address[1] = 0U;
    nonlocal.address[2] = 113U; nonlocal.address[3] = 7U;
    assert(nexus_linux_socket_bind((uint64_t)conflict,
        (uint64_t)(uintptr_t)&nonlocal, sizeof(nonlocal)) == -99LL);

    assert(nexus_linux_socket_close((uint64_t)fd) == 0);
    assert(nexus_linux_socket_is_fd((uint64_t)duplicate));
    assert(nexus_linux_socket_close((uint64_t)duplicate) == 0);
    assert(nexus_linux_socket_close((uint64_t)unconnected) == 0);
    assert(nexus_linux_socket_close((uint64_t)conflict) == 0);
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
    test_udp_socket_bind_send_recv_and_descriptor_dup();
    test_udp_socket_bind_send_recv_and_descriptor_dup();
    test_process_cleanup_does_not_remove_other_process_sockets();
    puts("NEXUS LINUX IPV4 TCP/UDP SOCKET TESTS PASSED");
    return 0;
}
